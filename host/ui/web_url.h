#ifndef MIME_UI_WEB_URL_H
#define MIME_UI_WEB_URL_H

#include <mime/abi.h>
#include <stddef.h>
#include <arpa/inet.h>

/* Validate the fixed-size request before converting or handing it to a desktop parser.
 * Association matching belongs to the handler. Keep the original spelling and escaping. */
static inline size_t mime_web_url_length(const MimeShellUrl *request)
{
    const uint16_t *url = request->url;
    static const char prefix[] = "http";
    for (size_t i = 0; i < sizeof(prefix) - 1; i++)
        if ((url[i] | 0x20) != prefix[i])
            return 0;
    size_t i = 4;
    if ((url[i] | 0x20) == 's')
        i++;
    if (url[i] != ':' || url[i + 1] != '/' || url[i + 2] != '/')
        return 0;
    i += 3;
    size_t host = i;
    const size_t capacity = sizeof(request->url) / sizeof(url[0]);
    size_t end = i;
    for (; end < capacity && url[end] && url[end] != '/' && url[end] != '?' && url[end] != '#'; end++) {
        if (url[end] == '@') {
            if (host != i)
                return 0;
            host = end + 1;
        }
    }
    if (end == capacity || host == end)
        return 0;
    size_t port = host;
    if (url[host] == '[') {
        char address[INET6_ADDRSTRLEN];
        size_t used = 0;
        for (port = host + 1; port < end && url[port] != ']' && url[port] != '%'; port++) {
            if (used + 1 >= sizeof(address) || url[port] > 127)
                return 0;
            address[used++] = (char)url[port];
        }
        address[used] = 0;
        struct in6_addr parsed;
        if (inet_pton(AF_INET6, address, &parsed) != 1)
            return 0;
        if (port < end && url[port] == '%') {
            if (end - port < 5 || url[port + 1] != '2' || url[port + 2] != '5' || url[port + 3] == ']')
                return 0;
            while (++port < end && url[port] != ']') {}
        }
        if (port == end || url[port++] != ']')
            return 0;
    } else {
        while (port < end && url[port] != ':') {
            if (url[port] == '[' || url[port] == ']')
                return 0;
            port++;
        }
        if (port == host)
            return 0;
    }
    if (port < end) {
        if (url[port++] != ':')
            return 0;
        unsigned value = 0;
        for (; port < end; port++) {
            if (url[port] < '0' || url[port] > '9')
                return 0;
            value = value * 10 + url[port] - '0';
            if (value > 65535)
                return 0;
        }
    }
    for (; i < capacity; i++) {
        uint16_t c = url[i];
        if (!c)
            return i;
        if (c <= 0x20 || c == 0x7f || c == '\\')
            return 0;
        if (c >= 0xd800 && c <= 0xdbff) {
            if (++i == capacity || url[i] < 0xdc00 || url[i] > 0xdfff)
                return 0;
        } else if (c >= 0xdc00 && c <= 0xdfff) {
            return 0;
        }
    }
    return 0;
}

#endif
