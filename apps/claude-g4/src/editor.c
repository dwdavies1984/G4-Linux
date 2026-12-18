/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "editor.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "buf.h"
#include "stream.h"

#define MAX_FILE (16L * 1024 * 1024)

static char *msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static char *msg(const char *fmt, ...)
{
	buf_t b;
	buf_init(&b);
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	if (n > 0) {
		char *s = malloc((size_t)n + 1);
		va_start(ap, fmt);
		vsnprintf(s, (size_t)n + 1, fmt, ap);
		va_end(ap);
		buf_appends(&b, s);
		free(s);
	}
	return buf_steal(&b);
}

int editor_is_write(const cJSON *input)
{
	const char *c = jstr(input, "command");
	return streq(c, "create") || streq(c, "str_replace") || streq(c, "insert");
}

static int read_text(const char *path, buf_t *out, char **err)
{
	struct stat sb;
	if (stat(path, &sb)) {
		*err = msg("The path %s does not exist.", path);
		return -1;
	}
	if (S_ISDIR(sb.st_mode)) {
		*err = msg("%s is a directory.", path);
		return -1;
	}
	if (sb.st_size > MAX_FILE) {
		*err = msg("%s is too large (%lld bytes) for the editor; use bash tools on it instead.",
			   path, (long long)sb.st_size);
		return -1;
	}
	FILE *f = fopen(path, "rb");
	if (!f) {
		*err = msg("Cannot open %s: %s", path, strerror(errno));
		return -1;
	}
	char chunk[8192];
	size_t n;
	buf_append(out, "", 0);
	while ((n = fread(chunk, 1, sizeof chunk, f)) > 0)
		buf_append(out, chunk, n);
	fclose(f);
	if (memchr(out->s, '\0', out->len)) {
		*err = msg("%s looks like a binary file; the editor only opens text.", path);
		return -1;
	}
	return 0;
}

static void make_parents(const char *path)
{
	char p[PATH_MAX];
	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++) {
		if (*s == '/') {
			*s = '\0';
			mkdir(p, 0755);
			*s = '/';
		}
	}
}

/* Replace the file's contents in one step, keeping its permissions. */
static int write_text(const char *path, const char *data, size_t len, char **err)
{
	char real[PATH_MAX];
	if (!realpath(path, real))
		snprintf(real, sizeof real, "%s", path);
	char tmp[PATH_MAX + 32];
	snprintf(tmp, sizeof tmp, "%s.claude-g4-tmp", real);
	mode_t mode = 0644;
	struct stat sb;
	if (stat(real, &sb) == 0)
		mode = sb.st_mode & 07777;
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	if (fd < 0) {
		*err = msg("Cannot write %s: %s", path, strerror(errno));
		return -1;
	}
	size_t done = 0;
	while (done < len) {
		ssize_t w = write(fd, data + done, len - done);
		if (w < 0) {
			if (errno == EINTR)
				continue;
			*err = msg("Cannot write %s: %s", path, strerror(errno));
			close(fd);
			unlink(tmp);
			return -1;
		}
		done += (size_t)w;
	}
	fchmod(fd, mode);
	if (close(fd) || rename(tmp, real)) {
		*err = msg("Cannot write %s: %s", path, strerror(errno));
		unlink(tmp);
		return -1;
	}
	return 0;
}

static long count_lines(const char *s, size_t len)
{
	if (!len)
		return 0;
	long n = 0;
	for (size_t i = 0; i < len; i++)
		if (s[i] == '\n')
			n++;
	return s[len - 1] == '\n' ? n : n + 1;
}

/* Lines from..to (1-based, inclusive) with numbers, like cat -n. */
static void numbered(buf_t *out, const char *s, size_t len, long from, long to)
{
	long line = 1;
	size_t i = 0;
	while (i < len && line <= to) {
		const char *nl = memchr(s + i, '\n', len - i);
		size_t end = nl ? (size_t)(nl - s) : len;
		if (line >= from)
			buf_printf(out, "%6ld\t%.*s\n", line, (int)(end - i), s + i);
		i = end + 1;
		line++;
	}
}

static long line_of(const char *s, size_t offset)
{
	long line = 1;
	for (size_t i = 0; i < offset; i++)
		if (s[i] == '\n')
			line++;
	return line;
}

static void clip(buf_t *b, int max_chars)
{
	if (max_chars > 0 && b->len > (size_t)max_chars) {
		b->len = (size_t)max_chars;
		b->s[b->len] = '\0';
		buf_printf(b, "\n[output cut at %d characters; view a smaller view_range to see more]", max_chars);
	}
}

static void list_dir(buf_t *out, const char *dir, int depth)
{
	struct dirent **ents;
	int n = scandir(dir, &ents, NULL, alphasort);
	if (n < 0)
		return;
	for (int i = 0; i < n; i++) {
		const char *name = ents[i]->d_name;
		if (name[0] != '.') {
			char *path;
			if (asprintf(&path, "%s/%s", strcmp(dir, "/") ? dir : "", name) >= 0) {
				buf_printf(out, "%s\n", path);
				struct stat sb;
				if (depth < 2 && lstat(path, &sb) == 0 && S_ISDIR(sb.st_mode))
					list_dir(out, path, depth + 1);
				free(path);
			}
		}
		free(ents[i]);
	}
	free(ents);
}

static char *snippet(const char *path, const char *s, size_t len, long first, long last)
{
	buf_t b;
	buf_init(&b);
	buf_printf(&b, "The file %s has been edited. Here's the result of running `cat -n` on a snippet of %s:\n",
		   path, path);
	numbered(&b, s, len, first < 1 ? 1 : first, last);
	buf_appends(&b, "Review the changes and make sure they are as expected. Edit the file again if necessary.");
	return buf_steal(&b);
}

char *editor_run(const cJSON *in, int max_chars, int *is_error)
{
	*is_error = 1;
	const char *cmd = jstr(in, "command");
	const char *given = jstr(in, "path");
	if (!cmd || !given)
		return msg("The editor needs a command and a path.");

	char path[PATH_MAX];
	if (given[0] == '/') {
		snprintf(path, sizeof path, "%s", given);
	} else {
		char cwd[PATH_MAX / 2];
		if (!getcwd(cwd, sizeof cwd))
			snprintf(cwd, sizeof cwd, ".");
		if ((size_t)snprintf(path, sizeof path, "%s/%.*s", cwd, PATH_MAX / 2 - 2, given) >= sizeof path)
			return msg("The path is too long.");
	}

	buf_t file, out;
	buf_init(&file);
	buf_init(&out);
	char *err = NULL;

	if (streq(cmd, "view")) {
		struct stat sb;
		if (stat(path, &sb)) {
			err = msg("The path %s does not exist.", path);
		} else if (S_ISDIR(sb.st_mode)) {
			buf_printf(&out, "Here are the files and directories up to 2 levels deep in %s, excluding hidden items:\n%s\n",
				   path, path);
			list_dir(&out, path, 1);
		} else if (read_text(path, &file, &err) == 0) {
			long n = count_lines(file.s, file.len), from = 1, to = n;
			const cJSON *vr = jget(in, "view_range");
			if (cJSON_IsArray(vr) && cJSON_GetArraySize(vr) == 2) {
				from = (long)cJSON_GetArrayItem(vr, 0)->valuedouble;
				to = (long)cJSON_GetArrayItem(vr, 1)->valuedouble;
				if (to == -1)
					to = n;
				if (from < 1 || from > (n ? n : 1) || to < from || to > n)
					err = msg("Invalid view_range [%ld, %ld]: the file has %ld lines.", from, to, n);
			}
			if (!err)
				numbered(&out, file.s, file.len, from, to);
		}
		clip(&out, max_chars);
	} else if (streq(cmd, "create")) {
		const char *text = jstr(in, "file_text");
		if (!text) {
			err = msg("create needs file_text.");
		} else {
			int existed = access(path, F_OK) == 0;
			make_parents(path);
			if (write_text(path, text, strlen(text), &err) == 0)
				buf_printf(&out, existed ? "File overwritten at: %s" : "File created successfully at: %s", path);
		}
	} else if (streq(cmd, "str_replace")) {
		const char *old = jstr(in, "old_str"), *new = jstr(in, "new_str");
		if (!new)
			new = "";
		if (!old || !*old) {
			err = msg("str_replace needs a non-empty old_str.");
		} else if (read_text(path, &file, &err) == 0) {
			size_t olen = strlen(old), count = 0;
			buf_t where;
			buf_init(&where);
			const char *hit = NULL;
			for (const char *p = file.s; (p = memmem(p, file.len - (size_t)(p - file.s), old, olen));
			     p += olen) {
				if (!count)
					hit = p;
				buf_printf(&where, "%s%ld", count ? ", " : "", line_of(file.s, (size_t)(p - file.s)));
				count++;
			}
			if (count == 0) {
				err = msg("No replacement was performed, old_str `%.*s%s` did not appear verbatim in %s.",
					  olen > 300 ? 300 : (int)olen, old, olen > 300 ? "..." : "", path);
			} else if (count > 1) {
				err = msg("No replacement was performed. Multiple occurrences of old_str in lines %s. "
					  "Please ensure it is unique.", buf_str(&where));
			} else {
				size_t at = (size_t)(hit - file.s);
				buf_t edited;
				buf_init(&edited);
				buf_append(&edited, file.s, at);
				buf_appends(&edited, new);
				buf_append(&edited, file.s + at + olen, file.len - at - olen);
				if (write_text(path, edited.s, edited.len, &err) == 0) {
					long first = line_of(edited.s, at);
					long last = first + count_lines(new, strlen(new));
					char *s = snippet(path, edited.s, edited.len, first - 4, last + 4);
					buf_appends(&out, s);
					free(s);
				}
				buf_free(&edited);
			}
			buf_free(&where);
		}
	} else if (streq(cmd, "insert")) {
		const cJSON *at = jget(in, "insert_line");
		const char *text = jstr(in, "insert_text");
		if (!text)
			text = jstr(in, "new_str");
		if (!cJSON_IsNumber(at) || !text) {
			err = msg("insert needs insert_line and insert_text.");
		} else if (read_text(path, &file, &err) == 0) {
			long n = count_lines(file.s, file.len), line = (long)at->valuedouble;
			if (line < 0 || line > n) {
				err = msg("Invalid insert_line %ld: it must be between 0 and %ld.", line, n);
			} else {
				size_t off = 0;
				for (long l = 0; l < line && off < file.len; off++)
					if (file.s[off] == '\n')
						l++;
				buf_t edited;
				buf_init(&edited);
				buf_append(&edited, file.s, off);
				if (off && edited.s[off - 1] != '\n')
					buf_appends(&edited, "\n");
				buf_appends(&edited, text);
				if (!*text || text[strlen(text) - 1] != '\n')
					buf_appends(&edited, "\n");
				buf_append(&edited, file.s + off, file.len - off);
				if (write_text(path, edited.s, edited.len, &err) == 0) {
					char *s = snippet(path, edited.s, edited.len, line - 3,
							  line + count_lines(text, strlen(text)) + 4);
					buf_appends(&out, s);
					free(s);
				}
				buf_free(&edited);
			}
		}
	} else if (streq(cmd, "undo_edit")) {
		err = msg("undo_edit isn't available in this editor version; use str_replace to change the text back.");
	} else {
		err = msg("Unknown editor command: %s", cmd);
	}

	buf_free(&file);
	if (err) {
		buf_free(&out);
		return err;
	}
	*is_error = 0;
	return buf_steal(&out);
}
