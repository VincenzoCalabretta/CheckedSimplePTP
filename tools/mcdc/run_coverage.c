#define _GNU_SOURCE
#include "gate.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_PROFILES 8192

struct profile_list {
    char *paths[MAX_PROFILES];
    size_t count;
};

static int failures;

static void fail(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    (void)vfprintf(stderr, fmt, ap);
    va_end(ap);
    failures++;
}

static int run_command(char *const argv[], const char *stdout_path)
{
    pid_t pid = fork();

    if (pid < 0) {
        fail("fork failed: %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        if (stdout_path != NULL) {
            int fd = open(stdout_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0) {
                _exit(126);
            }
            (void)close(fd);
        }
        execvp(argv[0], argv);
        (void)fprintf(stderr, "exec %s failed: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        fail("waitpid failed: %s\n", strerror(errno));
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fail("command failed (%s, status %d)\n", argv[0],
             WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

static int run_command_both(char *const argv[], const char *log_path)
{
    pid_t pid = fork();

    if (pid < 0) {
        fail("fork failed: %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0) {
            _exit(126);
        }
        (void)close(fd);
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) {
        fail("waitpid failed: %s\n", strerror(errno));
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fail("build command failed; see %s\n", log_path);
        return -1;
    }
    return 0;
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        fail("mkdir %s: %s\n", path, strerror(errno));
    }
}

/* Atomically point ./coverage-latest at this run's output directory. */
static void update_latest_symlink(const char *out_dir)
{
    char temp[128];
    (void)snprintf(temp, sizeof(temp), ".coverage-latest.%ld", (long)getpid());
    (void)unlink(temp);
    if (symlink(out_dir, temp) != 0) {
        fail("symlink %s: %s\n", temp, strerror(errno));
        return;
    }
    if (rename(temp, "coverage-latest") != 0) {
        fail("rename %s to coverage-latest: %s\n", temp, strerror(errno));
        (void)unlink(temp);
    }
}

static int has_suffix(const char *s, const char *suffix)
{
    size_t sl = strlen(s);
    size_t xl = strlen(suffix);

    return sl >= xl && strcmp(s + sl - xl, suffix) == 0;
}

static void collect_profiles(const char *dir, struct profile_list *list)
{
    DIR *d = opendir(dir);

    if (d == NULL) {
        fail("opendir %s: %s\n", dir, strerror(errno));
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (!has_suffix(ent->d_name, ".profraw")) {
            continue;
        }
        if (list->count >= MAX_PROFILES) {
            fail("too many profiles in %s\n", dir);
            break;
        }
        size_t len = strlen(dir) + strlen(ent->d_name) + 2u;
        char *path = malloc(len);
        if (path == NULL) {
            fail("out of memory\n");
            break;
        }
        (void)snprintf(path, len, "%s/%s", dir, ent->d_name);
        list->paths[list->count++] = path;
    }
    (void)closedir(d);
}

static int merge_profiles(const char *profdata, const char *dir,
                          const char *llvm_profdata, struct profile_list *list)
{
    char *argv[MAX_PROFILES + 8];
    size_t argc = 0;

    collect_profiles(dir, list);
    if (list->count == 0u) {
        fail("no profiles collected in %s\n", dir);
        return -1;
    }
    argv[argc++] = (char *)llvm_profdata;
    argv[argc++] = "merge";
    argv[argc++] = "-sparse";
    for (size_t i = 0; i < list->count; i++) {
        argv[argc++] = list->paths[i];
    }
    argv[argc++] = "-o";
    argv[argc++] = (char *)profdata;
    argv[argc] = NULL;
    return run_command(argv, NULL);
}

static char *resolve_glob(const char *pattern)
{
    glob_t g;
    memset(&g, 0, sizeof(g));

    if (glob(pattern, 0, NULL, &g) != 0 || g.gl_pathc != 1u) {
        fail("cannot resolve %s (matches=%zu)\n", pattern, g.gl_pathc);
        globfree(&g);
        return strdup("/nonexistent");
    }
    char *result = strdup(g.gl_pathv[0]);
    globfree(&g);
    return result;
}

static char *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long n;

    if (f == NULL) {
        fail("cannot open %s\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fail("cannot size %s\n", path);
        (void)fclose(f);
        return NULL;
    }
    buf = malloc((size_t)n + 1u);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fail("cannot read %s\n", path);
        free(buf);
        (void)fclose(f);
        return NULL;
    }
    (void)fclose(f);
    buf[n] = '\0';
    *len = (size_t)n;
    return buf;
}

static void generate_html(const char *unit, const char *object, const char *profdata,
                          const char *llvm_cov, const char *out_dir)
{
    char profile_arg[1024];
    char output_arg[1024];
    char html_dir[1024];

    (void)snprintf(html_dir, sizeof(html_dir), "%s/html/%s", out_dir, unit);
    (void)snprintf(profile_arg, sizeof(profile_arg), "-instr-profile=%s", profdata);
    (void)snprintf(output_arg, sizeof(output_arg), "-output-dir=%s", html_dir);
    char *argv[] = {
        (char *)llvm_cov, "show", (char *)object, profile_arg, "-format=html",
        output_arg, "--show-branches=count", "--show-mcdc", NULL
    };
    (void)run_command(argv, NULL);
}

static void generate_merged_html(const char *out_dir, const char *profdata_tool,
                                 const char *llvm_cov)
{
    char core_prof[1024];
    char manager_prof[1024];
    char guest_prof[1024];
    char all_prof[1024];
    char html_dir[1024];
    char profile_arg[1024];
    char output_arg[1024];

    (void)snprintf(core_prof, sizeof(core_prof), "%s/core.profdata", out_dir);
    (void)snprintf(manager_prof, sizeof(manager_prof), "%s/manager.profdata", out_dir);
    (void)snprintf(guest_prof, sizeof(guest_prof), "%s/guest.profdata", out_dir);
    (void)snprintf(all_prof, sizeof(all_prof), "%s/all.profdata", out_dir);
    char *merge_argv[] = {
        (char *)profdata_tool, "merge", "-sparse", core_prof, manager_prof, guest_prof,
        "-o", all_prof, NULL
    };
    if (run_command(merge_argv, NULL) != 0) {
        return;
    }
    char *manager_obj = resolve_glob("bazel-bin/_solib_k8/*/libmanager.so");
    char *core_obj = resolve_glob("bazel-bin/_solib_k8/*/libcore.so");
    (void)snprintf(html_dir, sizeof(html_dir), "%s/html/merged", out_dir);
    (void)snprintf(profile_arg, sizeof(profile_arg), "-instr-profile=%s", all_prof);
    (void)snprintf(output_arg, sizeof(output_arg), "-output-dir=%s", html_dir);
    char *show_argv[] = {
        (char *)llvm_cov, "show", manager_obj, "-object", core_obj, "-object",
        "bazel-bin/src/guest/guest_cov.elf", profile_arg, "-format=html", output_arg,
        "--show-branches=count", "--show-mcdc", NULL
    };
    (void)run_command(show_argv, NULL);
    free(manager_obj);
    free(core_obj);
}

static void gate_unit(const char *unit, const char *object, const char *profdata,
                      const char *manifest, const char *llvm_cov, const char *json_path)
{
    char profile_arg[1024];
    char *export_argv[] = {
        (char *)llvm_cov, "export", (char *)object, profile_arg, "-summary-only", NULL
    };

    if (snprintf(profile_arg, sizeof(profile_arg), "-instr-profile=%s", profdata) >=
        (int)sizeof(profile_arg)) {
        fail("profile path too long\n");
        return;
    }
    (void)printf("\n=== %s coverage ===\n", unit);
    if (run_command(export_argv, json_path) != 0) {
        return;
    }
    size_t json_len = 0;
    char *json = read_all(json_path, &json_len);
    if (json == NULL) {
        return;
    }
    if (mcdc_gate_check(json, json_len, manifest, stdout) != 0) {
        failures++;
        (void)fprintf(stderr, "coverage gate failed for %s\n", unit);
    }
    free(json);
}

static int run_test(const char *unit, const char *test_dir, const char *name,
                    const char *elf_env, const char *guest_cov_dir, const char *out_dir)
{
    char path[1024];
    char profile[1024];
    (void)snprintf(path, sizeof(path), "bazel-bin/tests/%s/%s", test_dir, name);
    (void)snprintf(profile, sizeof(profile), "%s/profiles/%s/%s-%%p-%%m.profraw", out_dir,
                   unit, name);
    if (setenv("LLVM_PROFILE_FILE", profile, 1) != 0) {
        fail("setenv failed\n");
        return -1;
    }
    if (elf_env != NULL) {
        (void)setenv("GUEST_ELF", elf_env, 1);
    } else {
        (void)unsetenv("GUEST_ELF");
    }
    if (guest_cov_dir != NULL) {
        (void)setenv("PTP_COV_DIR", guest_cov_dir, 1);
    } else {
        (void)unsetenv("PTP_COV_DIR");
    }
    char *argv[] = { path, NULL };
    return run_command(argv, NULL);
}

int main(void)
{
    const char *workspace = getenv("BUILD_WORKSPACE_DIRECTORY");
    if (workspace != NULL && chdir(workspace) != 0) {
        fail("cannot chdir to %s: %s\n", workspace, strerror(errno));
        return 1;
    }
    const char *profdata_tool = getenv("LLVM_PROFDATA");
    if (profdata_tool == NULL) {
        profdata_tool = "llvm-profdata";
    }
    const char *cov_tool = getenv("LLVM_COV");
    if (cov_tool == NULL) {
        cov_tool = "llvm-cov";
    }

    char out_dir[512];
    (void)snprintf(out_dir, sizeof(out_dir), "/tmp/safe_ptp_coverage_%ld", (long)getpid());
    make_dir(out_dir);
    update_latest_symlink(out_dir);
    char dir[1024];
    const char *units[3] = { "core", "manager", "guest" };
    for (unsigned i = 0; i < 3u; i++) {
        (void)snprintf(dir, sizeof(dir), "%s/profiles", out_dir);
        make_dir(dir);
        (void)snprintf(dir, sizeof(dir), "%s/profiles/%s", out_dir, units[i]);
        make_dir(dir);
    }
    (void)printf("coverage output: %s\n", out_dir);

    char *build_argv[] = {
        "bazel", "build", "--config=coverage-mcdc",
        "//src/ptp:core",
        "//src/guest:guest",
        "//src/guest:guest_cov",
        "//tests/unit:all",
        "//tests/integration:ring_sync_test",
        "//tests/integration:ring_failover_coverage_test",
        NULL
    };
    char build_log[1024];
    (void)snprintf(build_log, sizeof(build_log), "%s/build.log", out_dir);
    if (run_command_both(build_argv, build_log) != 0) {
        return 1;
    }
    size_t build_log_len = 0;
    char *build_text = read_all(build_log, &build_log_len);
    if (build_text != NULL) {
        if (strstr(build_text, "unsupported MC/DC") != NULL) {
            fail("a boolean decision exceeds the four-condition MC/DC limit; "
                 "see %s\n", build_log);
        }
        free(build_text);
    }

    static const char *core_tests[] = {
        "ptp_wire_test", "ptp_math_test", "ptp_servo_test", "ptp_select_test",
        "ptp_node_sim_test", "ptp_node_edge_test"
    };
    for (size_t i = 0; i < sizeof(core_tests) / sizeof(core_tests[0]); i++) {
        (void)run_test("core", "unit", core_tests[i], NULL, NULL, out_dir);
    }
    (void)run_test("manager", "unit", "manager_unit_test",
                   "bazel-bin/src/guest/guest.elf", NULL, out_dir);
    (void)run_test("manager", "integration", "ring_sync_test",
                   "bazel-bin/src/guest/guest_cov.elf", NULL, out_dir);
    char guest_dir[1024];
    (void)snprintf(guest_dir, sizeof(guest_dir), "%s/profiles/guest", out_dir);
    (void)run_test("manager", "integration", "ring_failover_coverage_test",
                   "bazel-bin/src/guest/guest_cov.elf", guest_dir, out_dir);

    char html_root[1024];
    (void)snprintf(html_root, sizeof(html_root), "%s/html", out_dir);
    make_dir(html_root);

    char profdata[1024];
    char json[1024];
    static struct profile_list core_profiles;
    static struct profile_list manager_profiles;
    static struct profile_list guest_profiles;

    (void)snprintf(dir, sizeof(dir), "%s/profiles/core", out_dir);
    (void)snprintf(profdata, sizeof(profdata), "%s/core.profdata", out_dir);
    (void)snprintf(json, sizeof(json), "%s/core.json", out_dir);
    if (merge_profiles(profdata, dir, profdata_tool, &core_profiles) == 0) {
        char *object = resolve_glob("bazel-bin/_solib_k8/*/libcore.so");
        static const char manifest[] =
            "src/ptp/ptp_math.c\n"
            "src/ptp/ptp_node.c\n"
            "src/ptp/ptp_select.c\n"
            "src/ptp/ptp_servo.c\n"
            "src/ptp/ptp_wire.c\n";
        gate_unit("core", object, profdata, manifest, cov_tool, json);
        generate_html("core", object, profdata, cov_tool, out_dir);
        free(object);
    }

    (void)snprintf(dir, sizeof(dir), "%s/profiles/manager", out_dir);
    (void)snprintf(profdata, sizeof(profdata), "%s/manager.profdata", out_dir);
    (void)snprintf(json, sizeof(json), "%s/manager.json", out_dir);
    if (merge_profiles(profdata, dir, profdata_tool, &manager_profiles) == 0) {
        char *object = resolve_glob("bazel-bin/_solib_k8/*/libmanager.so");
        static const char manifest[] = "src/manager/manager.c\n";
        gate_unit("manager", object, profdata, manifest, cov_tool, json);
        generate_html("manager", object, profdata, cov_tool, out_dir);
        free(object);
    }

    (void)snprintf(dir, sizeof(dir), "%s/profiles/guest", out_dir);
    (void)snprintf(profdata, sizeof(profdata), "%s/guest.profdata", out_dir);
    (void)snprintf(json, sizeof(json), "%s/guest.json", out_dir);
    if (merge_profiles(profdata, dir, profdata_tool, &guest_profiles) == 0) {
        static const char manifest[] = "src/guest/guest.c\n";
        gate_unit("guest", "bazel-bin/src/guest/guest_cov.elf", profdata, manifest, cov_tool,
                  json);
        generate_html("guest", "bazel-bin/src/guest/guest_cov.elf", profdata, cov_tool,
                      out_dir);
    }

    (void)printf("\n=== merged HTML report ===\n");
    generate_merged_html(out_dir, profdata_tool, cov_tool);

    for (size_t i = 0; i < core_profiles.count; i++) {
        free(core_profiles.paths[i]);
    }
    for (size_t i = 0; i < manager_profiles.count; i++) {
        free(manager_profiles.paths[i]);
    }
    for (size_t i = 0; i < guest_profiles.count; i++) {
        free(guest_profiles.paths[i]);
    }
    if (failures != 0) {
        (void)fprintf(stderr, "\nCOVERAGE FAILED (%d failures)\n", failures);
        return 1;
    }
    (void)printf("\nHTML reports: %s/html/merged/index.html (all units); "
                 "unit reports in html/{core,manager,guest}/index.html\n"
                 "(also via coverage-latest/html/...)\n",
                 out_dir);
    (void)printf("\nALL COVERAGE GATES PASSED\n");
    return 0;
}
