#define _DEFAULT_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <ps4_kit_io.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <stddef.h>
#include <string.h>

struct hostent *gethostbyname(const char *name)
{
    static _Thread_local struct hostent result;
    static _Thread_local struct in_addr address;
    static _Thread_local char hostname[256];
    static _Thread_local char *aliases[1];
    static _Thread_local char *addresses[2];
    char text[INET_ADDRSTRLEN];
    size_t length = 0;

    if (!name) {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }
    while (length < sizeof hostname && name[length]) {
        length++;
    }
    if (length == 0 || length == sizeof hostname || ps4_net_resolve(name, text, sizeof text) != 1 ||
        inet_pton(AF_INET, text, &address) != 1) {
        h_errno = HOST_NOT_FOUND;
        return NULL;
    }

    memcpy(hostname, name, length + 1);
    aliases[0] = NULL;
    addresses[0] = (char *)&address;
    addresses[1] = NULL;
    result.h_name = hostname;
    result.h_aliases = aliases;
    result.h_addrtype = AF_INET;
    result.h_length = sizeof address;
    result.h_addr_list = addresses;
    return &result;
}
