/* Host validation for the fixed-size guest shell request on both desktop backends. */
#include "ui/web_url.h"
#include <assert.h>
#include <string.h>

static MimeShellUrl request(const char *text)
{
    MimeShellUrl result = {.op = MIME_SHELL_URL};
    for (size_t i = 0; text[i]; i++)
        result.url[i] = (unsigned char)text[i];
    return result;
}

int main(void)
{
    const char *good[] = {"http://example.org", "HTTPS://[::1]:443/a?x=2#f",
                          "https://user@example.org:65535/a%20b"};
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        MimeShellUrl url = request(good[i]);
        assert(mime_web_url_length(&url) == strlen(good[i]));
    }
    const char *bad[] = {"file:///etc", "https://", "https:///path", "https://user@:443",
                         "https://[::1", "https://[z]:1", "http://a:65536", "http://a:word",
                         "http://a/b\\c", "http://a/\n"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        MimeShellUrl url = request(bad[i]);
        assert(!mime_web_url_length(&url));
    }
    MimeShellUrl url = request("https://a/");
    size_t start = strlen("https://a/");
    url.url[start] = 0xd83d;
    assert(!mime_web_url_length(&url));
    url.url[start + 1] = 0xde00;
    assert(mime_web_url_length(&url) == start + 2);
    size_t capacity = sizeof(url.url) / sizeof(url.url[0]);
    for (size_t i = start; i < capacity; i++)
        url.url[i] = 'a';
    assert(!mime_web_url_length(&url));
    url.url[capacity - 1] = 0;
    assert(mime_web_url_length(&url) == capacity - 1);
    return 0;
}
