/**
 * @file device_name_test.c
 * @brief Unit tests for plugin/device_name_inc.h: resolving the device name
 *        from audio8dj.conf and rewriting its name lines.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "device_name_inc.h"

/** Resolves text for serial and returns the name in a static buffer. */
static const char *Resolve(const char *text, const char *serial)
{
    static char out[A8DJ_NAME_MAX];
    A8DJ_ResolveName(text, serial, out, sizeof(out));
    return out;
}

/** Renders a name line into text and returns the result in a static buffer. */
static const char *Render(const char *text, const char *key, const char *name)
{
    static char out[512];
    assert(A8DJ_RenderName(text, key, name, out, sizeof(out)) == 0);
    return out;
}

/** Default, global and per-serial names, comments, empty values and truncation. */
static void TestResolve(void)
{
    assert(!strcmp(Resolve(NULL, "SN-A"), A8DJ_DEFAULT_NAME));
    assert(!strcmp(Resolve("preset=low\n", "SN-A"), A8DJ_DEFAULT_NAME));
    assert(!strcmp(Resolve("name = Studio \n", "SN-A"), "Studio"));
    assert(!strcmp(Resolve("name=Studio\nname.SN-A=Live\n", "SN-A"), "Live"));
    assert(!strcmp(Resolve("name.SN-A=Live\nname=Studio\n", "SN-A"), "Live"));   // per serial wins in any order
    assert(!strcmp(Resolve("name=Studio\nname.SN-A=Live\n", "SN-B"), "Studio"));
    assert(!strcmp(Resolve("name.SN-A=Live\n", ""), A8DJ_DEFAULT_NAME));         // no serial known yet
    assert(!strcmp(Resolve("# name=Old\n  #name=Old\n", "SN-A"), A8DJ_DEFAULT_NAME));
    assert(!strcmp(Resolve("name=\n", "SN-A"), A8DJ_DEFAULT_NAME));
    assert(!strcmp(Resolve("name.SN-A=  \nname=Studio\n", "SN-A"), "Studio"));
    assert(!strcmp(Resolve("name=One\nname=Two\n", "SN-A"), "Two"));
    assert(!strcmp(Resolve("name=A=B\r\n", "SN-A"), "A=B"));
    assert(!strcmp(Resolve("names=X\nname.SN-AB=Y\n", "SN-A"), A8DJ_DEFAULT_NAME));
    assert(!strcmp(Resolve("name=Last", "SN-A"), "Last"));                       // no final newline
    // 62 ASCII bytes plus a two-byte umlaut: the umlaut does not fit in 63 bytes.
    char text[128] = "name=";
    memset(text + 5, 'x', 62);
    strcpy(text + 67, "\xc3\xa4\n");
    const char *name = Resolve(text, "SN-A");
    assert(strlen(name) == 62 && name[61] == 'x');
    char small[8];
    A8DJ_ResolveName("name=Studio Live\n", "SN-A", small, sizeof(small));
    assert(!strcmp(small, "Studio"));                                        // no trailing space after the cut
}

/** Replacing, appending, removing and collapsing name lines; other lines stay. */
static void TestRender(void)
{
    assert(!strcmp(Render("", "name", "Studio"), "name=Studio\n"));
    assert(!strcmp(Render(NULL, "name", "Studio"), "name=Studio\n"));
    assert(!strcmp(Render("preset=low", "name.SN-A", "Live"), "preset=low\nname.SN-A=Live\n"));
    assert(!strcmp(Render("# keep\nname=Old\npreset=low\n", "name", "New"), "# keep\nname=New\npreset=low\n"));
    assert(!strcmp(Render("name=A\nname.SN-A=B\nname = C\n", "name", "D"), "name=D\nname.SN-A=B\n"));
    assert(!strcmp(Render("name=A\nname.SN-A=B\n", "name.SN-A", ""), "name=A\n"));
    assert(!strcmp(Render("name=A\n", "name", "  "), ""));
    assert(!strcmp(Render("# name=Old\n", "name", "New"), "# name=Old\nname=New\n"));
    assert(!strcmp(Render("x=1\n", "name", " Two\nLines "), "x=1\nname=Two\n"));    // one line only
    char tiny[8];
    assert(A8DJ_RenderName("preset=low\n", "name", "Studio", tiny, sizeof(tiny)) == -1);
}

/** Runs all device name tests. */
int main(void)
{
    TestResolve();
    TestRender();
    printf("PASS: device name resolve (default, per serial, comments, truncation) and render\n");
    return 0;
}
