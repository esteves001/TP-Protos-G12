#include <stdio.h>     /* for printf */
#include <stdlib.h>    /* for exit */
#include <limits.h>    /* LONG_MIN et al */
#include <string.h>    /* memset */
#include <errno.h>
#include <getopt.h>

#include "args.h"

static unsigned short
port(const char* s)
{
    char* end = 0;
    const long sl = strtol(s, &end, 10);

    if (end == s || '\0' != *end
        || ((LONG_MIN == sl || LONG_MAX == sl) && ERANGE == errno)
        || sl < 1 || sl > USHRT_MAX)
    {
        fprintf(stderr, "port should be in the range of 1-65535: %s\n", s);
        exit(1);
        return 1;
    }
    return (unsigned short)sl;
}

static void
user(char* s, struct users* user)
{
    char* p = strchr(s, ':');
    if (p == NULL)
    {
        fprintf(stderr, "password not found\n");
        exit(1);
    }
    else
    {
        *p = 0;
        p++;
        // RFC 1929: nombre y clave de 1 a 255 bytes. Vale también para -a.
        if (*s == 0 || *p == 0 || strlen(s) > 255 || strlen(p) > 255)
        {
            fprintf(stderr, "user name and password must have 1 to 255 bytes: %s\n", s);
            exit(1);
        }
        user->name = s;
        user->pass = p;
    }
}

/**
 * true si `s' es un argumento válido del protocolo de admin: bytes
 * imprimibles sin espacios, 0x21 a 0x7E (docs/protocolo-admin.txt §2). Una
 * credencial de -a con otros bytes (un espacio, un acento, un control) no
 * se podría mandar nunca en un AUTH: el servidor arrancaría con un admin
 * imposible de autenticar.
 */
static bool
admin_token(const char* s)
{
    for (const unsigned char* p = (const unsigned char*)s; *p != 0; p++)
    {
        if (*p < 0x21 || *p > 0x7E)
        {
            return false;
        }
    }
    return true;
}

static void
version(void)
{
    fprintf(stderr, "socks5v version 0.0\n"
            "ITBA Protocolos de Comunicación 2026/2 -- Grupo 12\n"
            "Basado en el esqueleto de Juan F. Codagnone (ITBA, 2017-2018).\n"
            "Trabajo práctico de uso académico, sin licencia propia.\n");
}

static void
usage(const char* progname, const int status)
{
    fprintf(
        stderr,
        "Usage: %s [OPTION]...\n"
        "\n"
        "   -h               Imprime la ayuda y termina.\n"
        "   -a <name>:<pass> Credencial del servicio de management.\n"
        "   -l <SOCKS addr>  Dirección (IPv4 o IPv6) donde servirá el proxy SOCKS.\n"
        "                    Por defecto todas: 0.0.0.0 y ::.\n"
        "   -L <conf  addr>  Dirección donde servirá el servicio de management.\n"
        "   -p <SOCKS port>  Puerto entrante conexiones SOCKS.\n"
        "   -P <conf port>   Puerto entrante conexiones configuracion\n"
        "   -u <name>:<pass> Usuario y contraseña de usuario que puede usar el proxy. Hasta 10.\n"
        "   -v               Imprime información sobre la versión y termina.\n"

        "\n",
        progname);
    exit(status);
}

void
parse_args(const int argc, char** argv, struct socks5args* args)
{
    memset(args, 0, sizeof(*args)); // sobre todo para setear en null los punteros de users

    args->socks_addr = NULL; // sin -l: 0.0.0.0 y :: (main.c)
    args->socks_port = 1080;

    args->mng_addr = "127.0.0.1";
    args->mng_port = 8080;

    args->disectors_enabled = true;

    int c;
    int nusers = 0;

    while (true)
    {
        int option_index = 0;
        static struct option long_options[] = {
            {0, 0, 0, 0}
        };

        c = getopt_long(argc, argv, "a:hl:L:Np:P:u:v", long_options, &option_index);
        if (c == -1)
            break;

        switch (c)
        {
        case 'a':
            // user() ya exige 1 a 255 bytes en cada parte
            user(optarg, &args->admin);
            if (!admin_token(args->admin.name) || !admin_token(args->admin.pass))
            {
                fprintf(stderr, "admin user name and password must be printable ASCII "
                                "without spaces (0x21-0x7E): %s\n", args->admin.name);
                exit(1);
            }
            break;
        case 'h':
            usage(argv[0], 0);
            break;
        case 'l':
            args->socks_addr = optarg;
            break;
        case 'L':
            args->mng_addr = optarg;
            break;
        case 'N':
            args->disectors_enabled = false;
            break;
        case 'p':
            args->socks_port = port(optarg);
            break;
        case 'P':
            args->mng_port = port(optarg);
            break;
        case 'u':
            if (nusers >= MAX_USERS)
            {
                fprintf(stderr, "maximun number of command line users reached: %d.\n", MAX_USERS);
                exit(1);
            }
            else
            {
                user(optarg, args->users + nusers);
                nusers++;
            }
            break;
        case 'v':
            version();
            exit(0);
        default:
            fprintf(stderr, "unknown argument %d.\n", c);
            exit(1);
        }
    }
    if (optind < argc)
    {
        fprintf(stderr, "argument not accepted: ");
        while (optind < argc)
        {
            fprintf(stderr, "%s ", argv[optind++]);
        }
        fprintf(stderr, "\n");
        exit(1);
    }
}
