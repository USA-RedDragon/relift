/**
 * @file test_control.c
 * @brief The control bridge (relift/control.h): published values and what a publish refuses, the protocol on plain
 * lines (status, get, list, subscribe with a watch list and changed-only events, errors), and a client over the real
 * Unix socket: a subscription's events every n presents, a line over the limit, and the places the bridge refuses to
 * listen on.
 */
#include "runner.h"

#include <relift/control.h>
#include <relift/frame.h>
#include <relift/settings.h>

#include "control_int.h"
#include "json_view.h"

#include <stdlib.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#endif

static const char *has(const rl_ctl_buf *b, const char *text) { return b->p ? strstr(b->p, text) : NULL; }

static void ask(rl_ctl_client *c, const char *line, rl_ctl_buf *out)
{
    out->n = 0;
    if (out->p)
        out->p[0] = 0;
    rl_ctl_handle(c, line, strlen(line), out);
}

TEST(control_json_views_bound_nested_arrays_and_reject_invalid_objects)
{
    const char text[] = "{\"items\":[{\"n\":[1,2]},false,[]]}";
    rl_json_view doc = {text, sizeof text - 1}, one, two;
    rl_json_view items = rl_json_get(doc, "items");
    CHECK_EQ(rl_json_next(&items, &one), 1);
    rl_json_view numbers = rl_json_get(one, "n");
    CHECK_EQ(rl_json_next(&numbers, &two), 1);
    CHECK(two.size == 1 && *two.data == '1');
    CHECK_EQ(rl_json_next(&numbers, &two), 1);
    CHECK(two.size == 1 && *two.data == '2');
    CHECK_EQ(rl_json_next(&numbers, &two), 0);
    CHECK_EQ(rl_json_next(&items, &one), 1);
    CHECK(one.size == 5 && !memcmp(one.data, "false", 5));
    CHECK_EQ(rl_json_next(&items, &one), 1);
    CHECK_EQ(rl_json_next(&one, &two), 0);
    CHECK_EQ(rl_json_next(&items, &one), 0);
    for (size_t n = 0; n < sizeof text - 1; ++n)
        CHECK(!rl_json_get((rl_json_view){text, n}, "items").data);
    const char duplicate[] = "{\"n\":1,\"n\":2}";
    CHECK(!rl_json_get((rl_json_view){duplicate, sizeof duplicate - 1}, "n").data);
    const char unfinished[] = "[{\"n\":[1";
    rl_json_view broken = {unfinished, sizeof unfinished - 1};
    CHECK_EQ(rl_json_next(&broken, &one), -1);
}

TEST(control_publish_takes_named_json_values_and_refuses_the_rest)
{
    rl_ctl_reset_values();
    CHECK(!relift_publish("a", "1"));
    CHECK(!relift_control_wants());
    rl_ctl_test_enable(true);
    CHECK(relift_publish("pos", "[1.5,2,-3]"));
    CHECK(relift_publish("map.name", "\"Kokiri\""));
    CHECK(relift_publish("obj", "{\"a\":{\"b\":[true,false,null]},\"c\":1e3}"));
    CHECK(!relift_publish("", "1"));
    CHECK(!relift_publish("bad name", "1"));
    CHECK(!relift_publish("x", ""));
    CHECK(!relift_publish("x", "1 2"));
    CHECK(!relift_publish("x", "{\"a\":}"));
    CHECK(!relift_publish("x", "\"line\nbreak\""));
    CHECK(!relift_publish("x", "[1,]"));
    CHECK(!relift_publish("x", "01"));
    CHECK(!relift_publish("x", "'s'"));
    char big[RL_CONTROL_VALUE_MAX + 8];
    memset(big, 'a', sizeof big);
    big[0] = '"';
    big[sizeof big - 2] = '"';
    big[sizeof big - 1] = 0;
    CHECK(!relift_publish("x", big));
    rl_ctl_test_enable(false);
    rl_ctl_reset_values();
}

TEST(control_protocol_answers_status_get_list_and_errors)
{
    rl_ctl_reset_values();
    rl_ctl_test_enable(true);
    CHECK(relift_publish("life", "12"));
    CHECK(relift_publish("map", "\"Market\""));
    rl_ctl_client c;
    rl_ctl_client_init(&c);
    rl_ctl_buf out = { 0 };

    ask(&c, "{\"id\":7,\"cmd\":\"status\"}", &out);
    CHECK(has(&out, "{\"id\":7,\"ok\":true,\"frame\":"));
    CHECK(has(&out, "\"protocol\":1"));
    CHECK(has(&out, "\"values\":{\"life\":12,\"map\":\"Market\"}"));
    CHECK(out.p[out.n - 1] == '\n');
    CHECK(relift_control_wants());
    CHECK(relift_publish("life", "12"));
    CHECK(!relift_control_wants());

    ask(&c, "{\"id\":\"q\",\"cmd\":\"get\",\"name\":\"map\"}", &out);
    CHECK(has(&out, "\"id\":\"q\",\"ok\":true"));
    CHECK(has(&out, "\"value\":\"Market\""));
    ask(&c, "{\"id\":1,\"cmd\":\"get\",\"name\":\"none\"}", &out);
    CHECK(has(&out, "\"ok\":false") && has(&out, "\"error\":\"not_found\""));
    ask(&c, "{\"id\":2,\"cmd\":\"get\"}", &out);
    CHECK(has(&out, "\"error\":\"bad_request\""));
    ask(&c, "{\"id\":3,\"cmd\":\"list\"}", &out);
    CHECK(has(&out, "\"names\":[\"life\",\"map\"]"));
    ask(&c, "{\"id\":4,\"cmd\":\"nope\"}", &out);
    CHECK(has(&out, "\"error\":\"unknown_cmd\""));
    ask(&c, "{\"cmd\":\"nope\"}", &out);
    CHECK(has(&out, "{\"id\":null,"));
    ask(&c, "not json", &out);
    CHECK(has(&out, "\"id\":null") && has(&out, "\"error\":\"bad_json\""));
    ask(&c, "[1,2]", &out);
    CHECK(has(&out, "\"error\":\"bad_request\""));
    ask(&c, "{\"id\":5}", &out);
    CHECK(has(&out, "\"id\":5") && has(&out, "\"error\":\"bad_request\""));
    ask(&c, "{\"id\":6,\"cmd\":\"unsubscribe\"}", &out);
    CHECK(has(&out, "\"ok\":true"));
    out.n = 0;
    rl_ctl_too_long(&out);
    CHECK(has(&out, "\"error\":\"too_long\""));
    rl_ctl_buf_free(&out);
    rl_ctl_test_enable(false);
    rl_ctl_reset_values();
}

TEST(control_subscription_sends_watched_values_every_n_frames)
{
    rl_ctl_reset_values();
    rl_ctl_test_enable(true);
    rl_ctl_client c;
    rl_ctl_client_init(&c);
    rl_ctl_buf out = { 0 }, ev = { 0 };
    ask(&c, "{\"id\":1,\"cmd\":\"subscribe\",\"every\":10,\"watch\":[\"a\",\"c\"]}", &out);
    CHECK(has(&out, "\"ok\":true") && has(&out, "\"every\":10") && has(&out, "\"watch\":2"));
    CHECK(rl_ctl_due(&c, 0));
    CHECK(!rl_ctl_event(&c, 0, &ev));
    CHECK(relift_publish("a", "1"));
    CHECK(relift_publish("b", "2"));
    CHECK(rl_ctl_event(&c, 0, &ev));
    CHECK(has(&ev, "\"event\":\"values\"") && has(&ev, "\"values\":{\"a\":1}"));
    CHECK(!has(&ev, "\"b\""));
    CHECK(!rl_ctl_due(&c, 9));
    CHECK(rl_ctl_due(&c, 10));
    ev.n = 0;
    CHECK(!rl_ctl_event(&c, 10, &ev));
    CHECK(relift_publish("c", "\"x\""));
    CHECK(rl_ctl_event(&c, 10, &ev));
    CHECK(has(&ev, "\"frame\":10") && has(&ev, "{\"a\":1,\"c\":\"x\"}"));
    ask(&c, "{\"id\":2,\"cmd\":\"subscribe\",\"every\":0}", &out);
    CHECK(has(&out, "\"error\":\"bad_request\""));
    ask(&c, "{\"id\":2,\"cmd\":\"subscribe\",\"watch\":\"a\"}", &out);
    CHECK(has(&out, "\"error\":\"bad_request\""));
    CHECK(c.subscribed);
    ask(&c, "{\"id\":3,\"cmd\":\"unsubscribe\"}", &out);
    CHECK(!c.subscribed);
    CHECK(!rl_ctl_event(&c, 100, &ev));
    rl_ctl_buf_free(&out);
    rl_ctl_buf_free(&ev);
    rl_ctl_test_enable(false);
    rl_ctl_reset_values();
}

TEST(control_changed_only_sends_the_first_sample_and_then_only_changes)
{
    rl_ctl_reset_values();
    rl_ctl_test_enable(true);
    rl_ctl_client c;
    rl_ctl_client_init(&c);
    rl_ctl_buf out = { 0 }, ev = { 0 };
    ask(&c, "{\"id\":1,\"cmd\":\"subscribe\",\"every\":1,\"changed\":true}", &out);
    CHECK(relift_publish("hearts", "3"));
    CHECK(relift_publish("map", "\"A\""));
    CHECK(rl_ctl_event(&c, 1, &ev));
    CHECK(has(&ev, "\"hearts\":3") && has(&ev, "\"map\":\"A\""));
    ev.n = 0;
    CHECK(relift_publish("hearts", "3"));
    CHECK(!rl_ctl_event(&c, 2, &ev));
    CHECK(relift_publish("hearts", "2"));
    CHECK(rl_ctl_event(&c, 3, &ev));
    CHECK(has(&ev, "{\"hearts\":2}") && !has(&ev, "map"));
    rl_ctl_buf_free(&out);
    rl_ctl_buf_free(&ev);
    rl_ctl_test_enable(false);
    rl_ctl_reset_values();
}

#if !defined(_WIN32)

static bool socket_path(char *path, size_t size, const char *dir, const char *name)
{
    const size_t limit = sizeof ((struct sockaddr_un *)0)->sun_path - 1;
    int n = snprintf(path, size, "%s/%s", dir, name);
    if (n >= 0 && (size_t)n <= limit && (size_t)n < size)
        return true;
    fprintf(stderr, "  control socket fixture path needs %d bytes; sun_path allows %zu: %s/%s\n",
            n, limit, dir, name);
    return false;
}

static int connect_to(const char *path)
{
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof a.sun_path, "%s", path);
    for (int i = 0; i < 100; i++) {
        if (connect(s, (struct sockaddr *)&a, sizeof a) == 0)
            return s;
        usleep(10000);
    }
    close(s);
    return -1;
}

/** @brief One line from the client within ms, "" when none. */
static const char *read_line(int s, char *buf, size_t cap, int ms)
{
    size_t n = 0;
    for (;;) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, ms) <= 0)
            break;
        char ch;
        if (read(s, &ch, 1) != 1)
            break;
        if (ch == '\n' || n + 1 >= cap)
            break;
        buf[n++] = ch;
    }
    buf[n] = 0;
    return buf;
}

TEST(control_socket_rejects_a_path_that_does_not_fit_sun_path)
{
    char path[sizeof ((struct sockaddr_un *)0)->sun_path + 1];
    char err[sizeof path + 100] = {0};
    memset(path, 'a', sizeof path - 1);
    path[0] = '/';
    path[sizeof path - 1] = '\0';
    CHECK(!rl_ctl_io_open(path, err, sizeof err));
    CHECK(strstr(err, "too long for a socket"));
    CHECK(strstr(err, path));
}

TEST(control_socket_serves_a_client_and_pushes_events)
{
    char dir[PATH_MAX], path[PATH_MAX], line[4096];
    CHECK(t_mkdtemp(dir, sizeof dir, "c.XXXXXX"));
    CHECK(socket_path(path, sizeof path, dir, "s"));
    rl_settings_reset();
    rl_settings_declare_runtime();
    CHECK(rl_settings_set("control.socket", path) == RL_SETTING_OK);
    rl_control_start();
    CHECK(!strcmp(rl_control_path(), path));
    struct stat st;
    CHECK(stat(path, &st) == 0 && S_ISSOCK(st.st_mode) && (st.st_mode & 077) == 0);
    CHECK(relift_publish("hello", "{\"x\":1}"));

    int s = connect_to(path);
    CHECK(s >= 0);
    const char *req = "{\"id\":1,\"cmd\":\"status\"}\n";
    CHECK(write(s, req, strlen(req)) > 0);
    read_line(s, line, sizeof line, 2000);
    CHECK(strstr(line, "\"id\":1,\"ok\":true") && strstr(line, "\"hello\":{\"x\":1}") && strstr(line, "\"clients\":1"));

    req = "{\"id\":2,\"cmd\":\"subscribe\",\"every\":2,\"watch\":[\"hello\",\"n\"]}\n";
    CHECK(write(s, req, strlen(req)) > 0);
    read_line(s, line, sizeof line, 2000);
    CHECK(strstr(line, "\"id\":2,\"ok\":true"));
    read_line(s, line, sizeof line, 2000);
    CHECK(strstr(line, "\"event\":\"values\"") && strstr(line, "\"hello\":{\"x\":1}"));
    for (int i = 1; i <= 3; i++) {
        rl_frame_presented();
        rl_frame_presented();
        CHECK(relift_publish("n", i == 1 ? "1" : i == 2 ? "2" : "3"));
        read_line(s, line, sizeof line, 2000);
        CHECK(strstr(line, "\"event\":\"values\""));
        char want[16];
        snprintf(want, sizeof want, "\"n\":%d", i);
        CHECK(strstr(line, want));
    }

    char *huge = malloc(RL_CTL_LINE_MAX + 100);
    memset(huge, 'x', RL_CTL_LINE_MAX + 99);
    huge[RL_CTL_LINE_MAX + 99] = '\n';
    for (size_t off = 0; off < RL_CTL_LINE_MAX + 100;) {
        ssize_t k = write(s, huge + off, RL_CTL_LINE_MAX + 100 - off);
        CHECK(k > 0);
        if (k <= 0)
            break;
        off += (size_t)k;
    }
    free(huge);
    for (int i = 0; i < 4; i++) {
        read_line(s, line, sizeof line, 2000);
        if (strstr(line, "too_long"))
            break;
    }
    CHECK(strstr(line, "\"error\":\"too_long\""));
    req = "{\"id\":9,\"cmd\":\"unsubscribe\"}\n";
    CHECK(write(s, req, strlen(req)) > 0);
    for (int i = 0; i < 6; i++) {
        read_line(s, line, sizeof line, 2000);
        if (strstr(line, "\"id\":9"))
            break;
    }
    CHECK(strstr(line, "\"id\":9,\"ok\":true"));
    close(s);

    rl_control_stop();
    CHECK(stat(path, &st) != 0);
    CHECK(!strcmp(rl_control_path(), ""));
    CHECK(!relift_publish("hello", "1"));
    rmdir(dir);
    rl_settings_reset();
}

TEST(control_socket_reports_actual_and_allowed_path_lengths)
{
    const size_t limit = sizeof ((struct sockaddr_un *)0)->sun_path - 1;
    char path[sizeof ((struct sockaddr_un *)0)->sun_path + 1];
    memset(path, 'x', sizeof path - 1);
    path[sizeof path - 1] = 0;
    char err[sizeof path + 100], lengths[80];
    snprintf(lengths, sizeof lengths, "%zu bytes; at most %zu bytes", strlen(path), limit);
    CHECK(!rl_ctl_io_open(path, err, sizeof err));
    CHECK(strstr(err, lengths));
    CHECK(strstr(err, path));
}

TEST(control_socket_refuses_open_folders_and_files_that_are_not_sockets)
{
    char dir[PATH_MAX], path[PATH_MAX], other[PATH_MAX];
    CHECK(t_mkdtemp(dir, sizeof dir, "c.XXXXXX"));
    rl_settings_reset();
    rl_settings_declare_runtime();

    CHECK(socket_path(other, sizeof other, dir, "open"));
    CHECK(mkdir(other, 0777) == 0);
    CHECK(chmod(other, 0777) == 0);
    CHECK(socket_path(path, sizeof path, other, "s"));
    CHECK(rl_settings_set("control.socket", path) == RL_SETTING_OK);
    rl_control_start();
    CHECK(!strcmp(rl_control_path(), ""));
    rl_control_stop();

    CHECK(socket_path(path, sizeof path, dir, "file"));
    int f = open(path, O_CREAT | O_WRONLY, 0600);
    CHECK(f >= 0);
    close(f);
    CHECK(rl_settings_set("control.socket", path) == RL_SETTING_OK);
    rl_control_start();
    CHECK(!strcmp(rl_control_path(), ""));
    CHECK(access(path, F_OK) == 0);
    rl_control_stop();
    unlink(path);

    rmdir(other);
    rmdir(dir);
    rl_settings_reset();
}

#endif
