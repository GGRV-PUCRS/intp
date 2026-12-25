/* SPDX-License-Identifier: MIT */
/*
 * test_plugin_dirs.c — where intp looks for plugins, and that it leaves out the
 * directories of the user when it can have more rights than the user who
 * started it. A getauxval() and a getuid() of the test stand for the kernel.
 * Its stat() and dlopen() note where intp looks and what it opens, and open
 * nothing.
 */

#include <sys/auxv.h>
#include <sys/stat.h>

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../src/core/core.h"
#include "../../src/core/plugin_loader.h"
#include "fake_files.h"
#include "intp_test.h"

static unsigned long secure; /* what the kernel says of the start (AT_SECURE) */
static uid_t other_user;     /* 1 when another user started intp */
static char seen[16];	     /* in order, the letter of each plugin opened and
			      * the number of each directory of the system */

static void note(char c)
{
	size_t n = strlen(seen);

	if (n < sizeof(seen) - 1)
		seen[n] = c;
}

unsigned long getauxval(unsigned long type)
{
	unsigned long (*real)(unsigned long) = dlsym(RTLD_NEXT, "getauxval");

	return type == AT_SECURE ? secure : real(type);
}

uid_t getuid(void)
{
	return geteuid() + other_user;
}

void *dlopen(const char *path, int mode)
{
	const char *name = strrchr(path, '-');

	(void)mode;
	if (name)
		note(name[1]);
	return NULL;
}

/* The directories 3 and 4 of docs/PLUGINS.md are never there. */
int stat(const char *path, struct stat *st)
{
	bool local = strcmp(path, "/usr/local/lib/intp/plugins") == 0;

	if (!local && strcmp(path, "/usr/lib/intp/plugins") != 0)
		return fstatat(AT_FDCWD, path, st, 0);
	note(local ? '3' : '4');
	errno = ENOENT;
	return -1;
}

/* What glibc before 2.33 makes of stat(). */
int __xstat(int version, const char *path, struct stat *st);

int __xstat(int version, const char *path, struct stat *st)
{
	(void)version;
	return stat(path, st);
}

/* Where intp looks with this --plugin-dir. `told` is whether it says that it
 * ignores the directories of the user. */
static const char *load(const char *option, bool *told)
{
	const char *const dirs[] = {option ? in_root(option) : NULL, NULL};
	int old = dup(STDERR_FILENO);
	FILE *f = tmpfile();
	char said[1024] = "";

	memset(seen, 0, sizeof(seen));
	INTP_EXPECT(f && dup2(fileno(f), STDERR_FILENO) >= 0);
	intp_plugin_load_all(&ctx, dirs, NULL, NULL);
	(void)dup2(old, STDERR_FILENO);
	close(old);
	if (f) {
		rewind(f);
		said[fread(said, 1, sizeof(said) - 1, f)] = '\0';
		fclose(f);
	}
	*told = strstr(said, "directories of the user are ignored") != NULL;
	return seen;
}

int main(void)
{
	char env[512];
	bool told;

	INTP_TEST_BEGIN("core/plugin-dirs");

	umask(022); /* intp takes nothing that everyone can write */
	if (begin_fake_files() != 0)
		return INTP_TEST_END();
	put("/option/intp-plugin-a.so", "a");
	put("/first/intp-plugin-b.so", "b");
	put("/second/intp-plugin-c.so", "c");
	put("/data/intp/plugins/intp-plugin-d.so", "d");
	put("/home/.local/share/intp/plugins/intp-plugin-e.so", "e");
	snprintf(env, sizeof(env), "%s/first:%s/second", root, root);
	setenv("HOME", in_root("/home"), 1);

	/* The order of docs/PLUGINS.md. */
	setenv("INTP_PLUGIN_DIR", env, 1);
	setenv("XDG_DATA_HOME", in_root("/data"), 1);
	INTP_EXPECT_STREQ(load("/option", &told), "abc34d");
	INTP_EXPECT(!told);
	unsetenv("XDG_DATA_HOME");
	intp_core_set_log_level(1);
	INTP_EXPECT_STREQ(load("/option", &told), "abc34e");
	INTP_EXPECT(!told);
	intp_core_set_log_level(0);

	/* With file capabilities, and then with setuid: only those of the
	 * system. intp says so when the user named one, and otherwise with
	 * -v. */
	for (int i = 0; i < 2; i++) {
		secure = i == 0;
		other_user = i == 1;
		setenv("INTP_PLUGIN_DIR", env, 1);
		INTP_EXPECT_STREQ(load(NULL, &told), "34");
		INTP_EXPECT(told);
		setenv("INTP_PLUGIN_DIR", "", 1);
		INTP_EXPECT_STREQ(load("/option", &told), "34");
		INTP_EXPECT(told);
		setenv("XDG_DATA_HOME", in_root("/data"), 1);
		INTP_EXPECT_STREQ(load(NULL, &told), "34");
		INTP_EXPECT(!told);
		unsetenv("XDG_DATA_HOME");
		intp_core_set_log_level(1);
		INTP_EXPECT_STREQ(load(NULL, &told), "34");
		INTP_EXPECT(told);
		intp_core_set_log_level(0);
		intp_plugin_load_all(&ctx, NULL, NULL, NULL);
	}

	end_fake_files();
	return INTP_TEST_END();
}
