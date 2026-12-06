/**
 * main.c - servidor proxy socks concurrente
 *
 * Interpreta los argumentos de línea de comandos, y monta un socket
 * pasivo.
 *
 * Todas las conexiones entrantes se manejarán en éste hilo.
 *
 * Se descargará en otro hilos las operaciones bloqueantes (resolución de
 * DNS utilizando getaddrinfo), pero toda esa complejidad está oculta en
 * el selector.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>
#include <errno.h>
#include <signal.h>

#include <unistd.h>
#include <sys/types.h>   // socket
#include <sys/socket.h>  // socket
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>   // inet_pton

#include "args.h"
#include "socks5.h"
#include "selector.h"
#include "socks5nio.h"
#include "admin.h"
#include "users.h"
#include "passive.h"
#include "resolv.h"
#include "metrics.h"

#define N(x) (sizeof(x) / sizeof((x)[0]))

/**
 * cuánto espera el apagado a los threads de resolución que sigan en
 * getaddrinfo (ver resolv_shutdown). Decisión de la etapa 2: esperar con
 * tope en vez de cancelarlos; en el peor caso (un DNS que no contesta) el
 * SIGTERM tarda esto de más.
 */
#define RESOLV_SHUTDOWN_SECONDS 5

// la escribe el handler de la señal: volatile sig_atomic_t (C11 7.14.1.1)
static volatile sig_atomic_t done = 0;

static void
sigterm_handler(const int signal) {
    // a stderr (stdout es solo para el registro de acceso) y con write:
    // printf no es async-signal-safe (el esqueleto lo usaba). Las dos
    // señales que llegan acá son de dos cifras (SIGINT 2, SIGTERM 15).
    char msg[] = "signal ??, cleaning up and exiting\n";
    msg[7] = (char) ('0' + (signal / 10) % 10);
    msg[8] = (char) ('0' + signal % 10);
    const ssize_t ignored = write(STDERR_FILENO, msg, sizeof(msg) - 1);
    (void) ignored;
    done = 1;
}

int
main(const int argc, char **argv) {
    struct socks5args args;
    parse_args(argc, argv, &args);

    // stdout lleva el registro de acceso, una línea por request: en modo
    // línea cada una sale entera y en el acto aunque stdout sea un pipe o
    // un archivo (si no, quedarían en el buffer de stdio hasta llenarlo).
    setvbuf(stdout, NULL, _IOLBF, 0);
    metrics_init();

    // usuarios de -u: con al menos uno, el hello exige usuario/contraseña.
    // El admin puede agregar más en caliente (ADDUSER).
    users_init();
    for(unsigned i = 0; i < MAX_USERS && args.users[i].name != NULL; i++) {
        switch(users_add(args.users[i].name, args.users[i].pass)) {
            case ADMIN_USER_OK:
                break;
            case ADMIN_USER_EXISTS:
                fprintf(stderr, "duplicate user: %s\n", args.users[i].name);
                return 1;
            default:
                fprintf(stderr, "cannot add user: %s\n", args.users[i].name);
                return 1;
        }
    }

    // no tenemos nada que leer de stdin
    close(0);

    const char       *err_msg = NULL;
    selector_status   ss      = SELECTOR_SUCCESS;
    fd_selector selector      = NULL;
    int         admin_fd      = -1;
    // sockets pasivos SOCKS: uno con -l, o 0.0.0.0 y :: sin -l
    int         servers[2]      = {-1, -1};
    const char *server_addrs[2] = {args.socks_addr, NULL};

    if (args.socks_addr == NULL) {
        server_addrs[0] = "0.0.0.0";
        server_addrs[1] = "::";
    }
    for (unsigned i = 0; i < N(servers) && server_addrs[i] != NULL; i++) {
        servers[i] = passive_socket(server_addrs[i], args.socks_port);
        if (servers[i] < 0) {
            if (i > 0 && (EAFNOSUPPORT == errno || EADDRNOTAVAIL == errno)) {
                // host sin IPv6: alcanza con IPv4
                fprintf(stderr, "sin IPv6 (%s): SOCKS solo en IPv4\n", strerror(errno));
                continue;
            }
            err_msg = (EINVAL == errno) ? "invalid SOCKS address (IPv4 or IPv6 literal)"
                                        : "unable to open SOCKS socket";
            goto finally;
        }
        // a stderr: stdout es solo para el registro de acceso
        fprintf(stderr, "Listening on TCP %s%s%s:%u\n", strchr(server_addrs[i], ':') ? "[" : "",
                server_addrs[i], strchr(server_addrs[i], ':') ? "]" : "",
                (unsigned)args.socks_port);
    }

    admin_fd = passive_socket(args.mng_addr, args.mng_port);
    if(admin_fd < 0) {
        err_msg = "unable to open management socket";
        goto finally;
    }
    fprintf(stderr, "Management on TCP %s:%u\n", args.mng_addr,
            (unsigned) args.mng_port);
    if(NULL == args.admin.name) {
        fprintf(stderr, "sin credencial de management (-a): todo AUTH va a fallar\n");
    }

    // registrar sigterm es útil para terminar el programa normalmente.
    // esto ayuda mucho en herramientas como valgrind.
    // Con sigaction y no signal(): compilando con _POSIX_C_SOURCE (sin
    // _DEFAULT_SOURCE), glibc le da a signal() semántica System V
    // (SA_RESETHAND): el handler sirve una sola vez y un segundo SIGTERM
    // (p. ej. durante la espera a los threads de DNS) mataba el proceso.
    // Bajo Rosetta (x86_64 emulado) moría ya con el primero. Sin
    // SA_RESTART: la espera del selector vuelve con EINTR.
    struct sigaction term = {
        .sa_handler = sigterm_handler,
    };
    sigemptyset(&term.sa_mask);
    sigaction(SIGTERM, &term, NULL);
    sigaction(SIGINT,  &term, NULL);
    // un peer que cierra mientras escribimos no debe matar el proceso
    signal(SIGPIPE, SIG_IGN);

    const struct selector_init conf = {
        // 1 s (el esqueleto usaba 10): aunque no haya actividad, el loop
        // vuelve a tiempo para que socksv5_sweep cierre las conexiones con
        // plazo vencido.
        .select_timeout = {
            .tv_sec  = 1,
            .tv_nsec = 0,
        },
    };
    if(0 != selector_init(&conf)) {
        err_msg = "initializing selector";
        goto finally;
    }

    selector = selector_new(1024);
    if(selector == NULL) {
        err_msg = "unable to create selector";
        goto finally;
    }
    const struct fd_handler socksv5 = {
        .handle_read       = socksv5_passive_accept,
        .handle_write      = NULL,
        .handle_close      = NULL, // nada que liberar
    };
    for (unsigned i = 0; i < N(servers); i++) {
        if (servers[i] < 0) {
            continue;
        }
        ss = selector_register(selector, servers[i], &socksv5, OP_READ, NULL);
        if (ss != SELECTOR_SUCCESS) {
            err_msg = "registering fd";
            goto finally;
        }
    }
    static const struct admin_ops admin_ops = {
        .user_add    = users_add,
        .user_del    = users_del,
        .user_passwd = users_passwd,
        .user_at     = users_at,
        .metric_at   = metrics_at,
    };
    struct admin_server admin_server = {
        .ops  = &admin_ops,
        .user = args.admin.name,
        .pass = args.admin.pass,
    };
    const struct fd_handler admin = {
        .handle_read       = admin_passive_accept,
    };
    ss = selector_register(selector, admin_fd, &admin, OP_READ, &admin_server);
    if(ss != SELECTOR_SUCCESS) {
        err_msg = "registering management fd";
        goto finally;
    }
    for(;!done;) {
        err_msg = NULL;
        ss = selector_select(selector);
        if(ss != SELECTOR_SUCCESS) {
            err_msg = "serving";
            goto finally;
        }
        socksv5_sweep(selector);
        admin_sweep(selector);
        passive_retry(selector);
    }
    // salida normal por SIGTERM/SIGINT: err_msg queda en NULL y ret en 0.
    // (el esqueleto seteaba err_msg = "closing" y terminaba con perror y
    //  código 1, lo que rompía `valgrind --error-exitcode' y los scripts.)

    int ret = 0;
finally:
    if(ss != SELECTOR_SUCCESS) {
        fprintf(stderr, "%s: %s\n", (err_msg == NULL) ? "": err_msg,
                                  ss == SELECTOR_IO
                                      ? strerror(errno)
                                      : selector_error(ss));
        ret = 2;
    } else if(err_msg) {
        perror(err_msg);
        ret = 1;
    }
    if(selector != NULL) {
        // libera las conexiones; las que estaban resolviendo abandonan su job
        selector_destroy(selector);
    }
    selector_close();
    if (!resolv_shutdown(RESOLV_SHUTDOWN_SECONDS)) {
        fprintf(stderr, "resoluciones de nombres en curso tras %d s: se sale igual\n",
                RESOLV_SHUTDOWN_SECONDS);
    }

    socksv5_pool_destroy();

    for (unsigned i = 0; i < N(servers); i++) {
        if (servers[i] >= 0) {
            close(servers[i]);
        }
    }
    if(admin_fd >= 0) {
        close(admin_fd);
    }
    return ret;
}
