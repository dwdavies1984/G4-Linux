/* SPDX-License-Identifier: GPL-2.0-or-later */
/* claude-g4: talk to Claude from a terminal on the PowerBook G4.
 *
 * A small agent in C. It streams Claude's replies from the Messages API,
 * runs the bash and text editor tools on this machine once the user approves
 * each call, and lets Claude search and read the web through Anthropic's
 * server-side tools. */
#define _GNU_SOURCE
#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include <readline/history.h>
#include <readline/readline.h>

#include "api.h"
#include "buf.h"
#include "editor.h"
#include "stream.h"
#include "tools.h"
#include "ui.h"

#define DEFAULT_MODEL "claude-opus-5-5"
#define RESULT_MAX 30000 /* characters of a command's output sent back to Claude */
#define VIEW_MAX 40000   /* the text editor's view limit */
#define MAX_RESUMES 10   /* pause_turn continuations in one turn */
#define MAX_STEPS 200    /* requests in one turn */

static api_config cfg = {
	.base_url = "https://api.anthropic.com",
	.model = DEFAULT_MODEL,
	.effort = "medium",
	.display = "summarized",
	.max_tokens = 64000,
	.web = 1,
	.fallbacks = 1,
};
static int opt_yes, show_thinking = 1, bash_timeout = 300, model_given;
static char project[PATH_MAX], session_file[PATH_MAX];

static cJSON *history;      /* the conversation: an array of messages */
static char *system_prompt; /* fixed for the whole conversation */
static char container_id[160];
static int always_bash, always_edit;
static bash_session shell;
static volatile sig_atomic_t interrupted;
static struct {
	double in, out, cache_read, cache_write, searches, fetches;
} used;

static char main_prompt[64], more_prompt[64];

/* ---------------------------------------------------------------- output */

static int at_line_start = 1, in_thinking;

static void out_text(const char *s)
{
	if (!*s)
		return;
	fputs(s, stdout);
	at_line_start = s[strlen(s) - 1] == '\n';
	fflush(stdout);
}

static void end_line(void)
{
	if (!at_line_start) {
		putchar('\n');
		at_line_start = 1;
	}
}

static void end_thinking(void)
{
	if (in_thinking) {
		printf("%s", C_RESET);
		end_line();
		putchar('\n');
		in_thinking = 0;
	}
}

static const char *or_empty(const char *s)
{
	return s ? s : "";
}

static void on_block_start(int index, const cJSON *b, void *ctx)
{
	(void)index, (void)ctx;
	const char *type = jstr(b, "type");
	if (!streq(type, "thinking"))
		end_thinking();
	if (streq(type, "fallback")) {
		const char *from = jstr(jget(b, "from"), "model"), *to = jstr(jget(b, "to"), "model");
		end_line();
		printf("%s(%s declined this; %s carried on)%s\n", C_YELLOW, from ? from : "the model",
		       to ? to : "a fallback model", C_RESET);
	}
}

static void on_text(int index, const char *type, const char *text, void *ctx)
{
	(void)index, (void)ctx;
	if (streq(type, "thinking")) {
		if (!show_thinking)
			return;
		if (!in_thinking) {
			end_line();
			printf("%s%s", C_DIM, C_ITALIC);
			in_thinking = 1;
		}
	} else {
		end_thinking();
	}
	out_text(text);
}

static void on_block_stop(int index, const cJSON *b, void *ctx)
{
	(void)index, (void)ctx;
	const char *type = jstr(b, "type");
	if (streq(type, "thinking")) {
		end_thinking();
	} else if (streq(type, "server_tool_use")) {
		const cJSON *in = jget(b, "input");
		const char *name = jstr(b, "name"), *what = jstr(in, "query");
		if (!what)
			what = jstr(in, "url");
		end_line();
		if (streq(name, "web_search"))
			printf("%s  searching the web: %s%s\n", C_CYAN, or_empty(what), C_RESET);
		else if (streq(name, "web_fetch"))
			printf("%s  reading %s%s\n", C_CYAN, or_empty(what), C_RESET);
		else
			printf("%s  (%s, on Anthropic's side)%s\n", C_DIM, or_empty(name), C_RESET);
	} else if (type && strstr(type, "_tool_result") && !streq(type, "tool_result")) {
		const cJSON *c = jget(b, "content");
		const char *code = jstr(c, "error_code");
		if (code) {
			printf("%s    failed: %s%s\n", C_RED, code, C_RESET);
		} else if (streq(type, "web_search_tool_result") && cJSON_IsArray(c)) {
			int n = cJSON_GetArraySize(c);
			printf("%s    %d result%s%s\n", C_DIM, n, n == 1 ? "" : "s", C_RESET);
		}
		at_line_start = 1;
	}
}

static const stream_handlers handlers = { on_block_start, on_text, on_block_stop };

/* ----------------------------------------------------------- small helpers */

static char *slurp(const char *path, size_t max)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	buf_t b;
	buf_init(&b);
	buf_append(&b, "", 0);
	char chunk[4096];
	size_t n;
	while (b.len < max && (n = fread(chunk, 1, sizeof chunk, f)) > 0)
		buf_append(&b, chunk, n);
	fclose(f);
	return buf_steal(&b);
}

static void trim(char *s)
{
	size_t n = strlen(s);
	while (n && strchr(" \t\r\n", s[n - 1]))
		s[--n] = '\0';
	size_t lead = strspn(s, " \t");
	if (lead)
		memmove(s, s + lead, n - lead + 1);
}

static void make_parents(const char *path, mode_t mode)
{
	char p[PATH_MAX];
	snprintf(p, sizeof p, "%s", path);
	for (char *s = p + 1; *s; s++) {
		if (*s == '/') {
			*s = '\0';
			mkdir(p, mode);
			*s = '/';
		}
	}
}

/* The value of "key<spaces>: value" in /proc-style text. */
static char *colon_field(const char *text, const char *key)
{
	size_t klen = strlen(key);
	for (const char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
		if (strncmp(p, key, klen))
			continue;
		const char *q = p + klen;
		q += strspn(q, " \t");
		if (*q != ':')
			continue;
		q++;
		const char *nl = strchr(q, '\n');
		char *v = strndup(q, nl ? (size_t)(nl - q) : strlen(q));
		trim(v);
		return v;
	}
	return NULL;
}

/* The value of KEY="value" in os-release style text. */
static char *eq_field(const char *text, const char *key)
{
	size_t klen = strlen(key);
	for (const char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
		if (strncmp(p, key, klen) || p[klen] != '=')
			continue;
		const char *q = p + klen + 1, *nl = strchr(q, '\n');
		char *v = strndup(q, nl ? (size_t)(nl - q) : strlen(q));
		trim(v);
		size_t n = strlen(v);
		if (n >= 2 && (v[0] == '"' || v[0] == '\'') && v[n - 1] == v[0]) {
			memmove(v, v + 1, n - 2);
			v[n - 2] = '\0';
		}
		return v;
	}
	return NULL;
}

/* Make tool output safe to send: valid UTF-8, no terminal escapes. */
static char *clean_text(const char *s, size_t n)
{
	buf_t b;
	buf_init(&b);
	buf_append(&b, "", 0);
	size_t i = 0;
	while (i < n) {
		unsigned char c = (unsigned char)s[i];
		if (c == 0x1b) { /* skip an escape sequence */
			i++;
			if (i < n && s[i] == '[') {
				i++;
				while (i < n && !((unsigned char)s[i] >= 0x40 && (unsigned char)s[i] <= 0x7e))
					i++;
			}
			i++;
			continue;
		}
		if (c < 0x80) {
			if (c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7f))
				buf_append(&b, s + i, 1);
			i++;
			continue;
		}
		size_t len = c >= 0xc2 && c <= 0xdf ? 2 : c >= 0xe0 && c <= 0xef ? 3 : c >= 0xf0 && c <= 0xf4 ? 4 : 0;
		int ok = len && i + len <= n;
		for (size_t k = 1; ok && k < len; k++)
			ok = ((unsigned char)s[i + k] & 0xc0) == 0x80;
		if (ok && len >= 3) {
			unsigned char d = (unsigned char)s[i + 1];
			if ((c == 0xe0 && d < 0xa0) || (c == 0xed && d >= 0xa0) || (c == 0xf0 && d < 0x90) ||
			    (c == 0xf4 && d >= 0x90))
				ok = 0;
		}
		if (ok) {
			buf_append(&b, s + i, len);
			i += len;
		} else {
			buf_appends(&b, "\xef\xbf\xbd"); /* U+FFFD */
			i++;
		}
	}
	return buf_steal(&b);
}

/* Keep long output's start and end, cut on character boundaries. */
static char *clip_result(const char *s)
{
	size_t n = strlen(s);
	if (n <= RESULT_MAX)
		return strdup(s);
	size_t head = RESULT_MAX / 2, tail = n - RESULT_MAX / 2;
	while (head && ((unsigned char)s[head] & 0xc0) == 0x80)
		head--;
	while (tail < n && ((unsigned char)s[tail] & 0xc0) == 0x80)
		tail++;
	buf_t b;
	buf_init(&b);
	buf_append(&b, s, head);
	buf_printf(&b, "\n[... %zu characters cut ...]\n", tail - head);
	buf_append(&b, s + tail, n - tail);
	return buf_steal(&b);
}

static const char *valid_effort(const char *e)
{
	static const char *levels[] = { "low", "medium", "high", "xhigh", "max" };
	for (size_t i = 0; i < sizeof levels / sizeof *levels; i++)
		if (e && !strcmp(e, levels[i]))
			return levels[i];
	return NULL;
}

/* ------------------------------------------------------- the system prompt */

static char *describe_machine(void)
{
	struct utsname u;
	uname(&u);
	char *model = slurp("/proc/device-tree/model", 256);
	if (!model || !*model) {
		free(model);
		model = slurp("/sys/devices/virtual/dmi/id/product_name", 256);
	}
	if (model)
		trim(model);
	char *cpuinfo = slurp("/proc/cpuinfo", 1 << 16);
	char *cpu = cpuinfo ? colon_field(cpuinfo, "cpu") : NULL;
	if (!cpu && cpuinfo)
		cpu = colon_field(cpuinfo, "model name");
	char *clock = cpuinfo ? colon_field(cpuinfo, "clock") : NULL;
	char *meminfo = slurp("/proc/meminfo", 1 << 14);
	char *mem = meminfo ? colon_field(meminfo, "MemTotal") : NULL;
	char *osr = slurp("/etc/os-release", 1 << 14);
	char *os = osr ? eq_field(osr, "PRETTY_NAME") : NULL;

	buf_t b;
	buf_init(&b);
	buf_printf(&b, "The computer: %s", model && *model ? model : "an unknown model");
	if (cpu) {
		buf_printf(&b, ", CPU %s", cpu);
		if (clock && atof(clock) > 0)
			buf_printf(&b, " at %.0f MHz", atof(clock));
	}
	if (mem && atol(mem) > 0)
		buf_printf(&b, ", %ld MB of RAM", atol(mem) / 1024);
	buf_printf(&b, ", running %s with Linux %s (%s).", os ? os : "Linux", u.release, u.machine);
	if (!strncmp(u.machine, "ppc", 3) || !strncmp(u.machine, "powerpc", 7))
		buf_appends(&b, " It is a 32-bit big-endian PowerPC machine, slow by today's standards: prefer light "
				"commands, avoid building large software or reading huge files unless asked, and keep "
				"command output short.");
	free(model), free(cpuinfo), free(cpu), free(clock), free(meminfo), free(mem), free(osr), free(os);
	return buf_steal(&b);
}

static char *build_system_prompt(void)
{
	char date[32];
	time_t t = time(NULL);
	strftime(date, sizeof date, "%Y-%m-%d", localtime(&t));
	char *machine = describe_machine();
	buf_t b;
	buf_init(&b);
	buf_printf(&b,
		   "You are Claude, working with the user through claude-g4, a small terminal client written in C.\n"
		   "%s\n"
		   "You can run shell commands with the bash tool and read or change files with the text editor "
		   "tool. The user sees each command and file change and approves it before it runs. Commands "
		   "start in %s. Give the text editor absolute paths.\n",
		   machine, project);
	if (cfg.web)
		buf_appends(&b, "Web search and web fetch run on Anthropic's servers, not on this computer.\n");
	buf_printf(&b,
		   "Today's date is %s.\n"
		   "Write for an 80-column terminal: plain text, short paragraphs, simple lists, and code in "
		   "fenced blocks. Avoid tables.",
		   date);
	free(machine);
	return buf_steal(&b);
}

/* ------------------------------------------------------------ conversation */

static cJSON *text_block(const char *text)
{
	cJSON *b = cJSON_CreateObject();
	cJSON_AddStringToObject(b, "type", "text");
	cJSON_AddStringToObject(b, "text", text);
	return b;
}

static cJSON *last_message(void)
{
	int n = cJSON_GetArraySize(history);
	return n ? cJSON_GetArrayItem(history, n - 1) : NULL;
}

static void add_message(const char *role, cJSON *content)
{
	cJSON *m = cJSON_CreateObject();
	cJSON_AddStringToObject(m, "role", role);
	cJSON_AddItemToObject(m, "content", content);
	cJSON_AddItemToArray(history, m);
}

/* A new user message, or more text in the last one if it is the user's (for
 * example tool results left by an interrupted turn). */
static void add_user_text(const char *text)
{
	cJSON *last = last_message();
	if (last && streq(jstr(last, "role"), "user")) {
		cJSON *content = cJSON_GetObjectItemCaseSensitive(last, "content");
		if (cJSON_IsArray(content)) {
			cJSON_AddItemToArray(content, text_block(text));
			return;
		}
	}
	cJSON *content = cJSON_CreateArray();
	cJSON_AddItemToArray(content, text_block(text));
	add_message("user", content);
}

static void truncate_history(int len)
{
	while (cJSON_GetArraySize(history) > len)
		cJSON_DeleteItemFromArray(history, cJSON_GetArraySize(history) - 1);
}

static int has_result_for(const cJSON *content, const char *id)
{
	const cJSON *b;
	cJSON_ArrayForEach(b, content)
	{
		if (streq(jstr(b, "tool_use_id"), id))
			return 1;
	}
	return 0;
}

/* The reply as it goes back into the conversation. If the API switched to a
 * fallback model mid-reply, what came before the switch keeps only its text
 * and completed server tool calls; everything after it stays. */
static cJSON *for_history(const cJSON *content)
{
	int last_fallback = -1, i = 0;
	const cJSON *b;
	cJSON_ArrayForEach(b, content)
	{
		if (streq(jstr(b, "type"), "fallback"))
			last_fallback = i;
		i++;
	}
	cJSON *out = cJSON_CreateArray();
	i = 0;
	cJSON_ArrayForEach(b, content)
	{
		const char *type = jstr(b, "type");
		int keep = 1;
		if (i < last_fallback) {
			int visible = streq(type, "text") || streq(type, "server_tool_use") || streq(type, "fallback") ||
				      (type && strstr(type, "_tool_result"));
			if (!visible)
				keep = 0;
			else if (streq(type, "server_tool_use") && !has_result_for(content, jstr(b, "id")))
				keep = 0;
		}
		if (keep)
			cJSON_AddItemToArray(out, cJSON_Duplicate(b, 1));
		i++;
	}
	return out;
}

static char *build_request(void)
{
	cJSON *r = cJSON_CreateObject();
	cJSON_AddStringToObject(r, "model", cfg.model);
	cJSON_AddNumberToObject(r, "max_tokens", cfg.max_tokens);
	cJSON_AddBoolToObject(r, "stream", 1);
	cJSON *system = cJSON_AddArrayToObject(r, "system");
	cJSON_AddItemToArray(system, text_block(system_prompt));
	cJSON_AddItemReferenceToObject(r, "messages", history);

	/* The same tools on every request: changing them would invalidate the
	 * thinking Claude has already done in this conversation. */
	cJSON *tools = cJSON_AddArrayToObject(r, "tools"), *t;
	t = cJSON_CreateObject();
	cJSON_AddStringToObject(t, "type", "bash_20250124");
	cJSON_AddStringToObject(t, "name", "bash");
	cJSON_AddItemToArray(tools, t);
	t = cJSON_CreateObject();
	cJSON_AddStringToObject(t, "type", "text_editor_20250728");
	cJSON_AddStringToObject(t, "name", "str_replace_based_edit_tool");
	cJSON_AddNumberToObject(t, "max_characters", VIEW_MAX);
	cJSON_AddItemToArray(tools, t);
	if (cfg.web) {
		t = cJSON_CreateObject();
		cJSON_AddStringToObject(t, "type", "web_search_20260318");
		cJSON_AddStringToObject(t, "name", "web_search");
		cJSON_AddItemToArray(tools, t);
		t = cJSON_CreateObject();
		cJSON_AddStringToObject(t, "type", "web_fetch_20260318");
		cJSON_AddStringToObject(t, "name", "web_fetch");
		cJSON_AddItemToArray(tools, t);
	}

	cJSON *thinking = cJSON_AddObjectToObject(r, "thinking");
	cJSON_AddStringToObject(thinking, "type", "adaptive");
	cJSON_AddStringToObject(thinking, "display", cfg.display);
	cJSON *oc = cJSON_AddObjectToObject(r, "output_config");
	cJSON_AddStringToObject(oc, "effort", cfg.effort);
	cJSON *cc = cJSON_AddObjectToObject(r, "cache_control"); /* cache the conversation so far */
	cJSON_AddStringToObject(cc, "type", "ephemeral");
	if (cfg.fallbacks)
		cJSON_AddStringToObject(r, "fallbacks", "default");
	if (container_id[0])
		cJSON_AddStringToObject(r, "container", container_id);

	char *s = cJSON_PrintUnformatted(r);
	cJSON_Delete(r); /* leaves the referenced history alone */
	return s;
}

/* --------------------------------------------------------- saved sessions */

static void default_session_file(void)
{
	const char *state = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
	if (state && *state)
		snprintf(session_file, sizeof session_file, "%s/claude-g4/session.json", state);
	else
		snprintf(session_file, sizeof session_file, "%s/.local/state/claude-g4/session.json", home ? home : ".");
}

static void save_session(void)
{
	cJSON *s = cJSON_CreateObject();
	cJSON_AddNumberToObject(s, "version", 1);
	cJSON_AddStringToObject(s, "model", cfg.model);
	cJSON_AddStringToObject(s, "system", system_prompt);
	cJSON_AddStringToObject(s, "container", container_id);
	cJSON_AddItemReferenceToObject(s, "messages", history);
	char *text = cJSON_PrintUnformatted(s);
	cJSON_Delete(s);
	if (!text)
		return;
	make_parents(session_file, 0700);
	char tmp[PATH_MAX + 8];
	snprintf(tmp, sizeof tmp, "%s.tmp", session_file);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd >= 0) {
		size_t n = strlen(text);
		int ok = write(fd, text, n) == (ssize_t)n;
		ok = !close(fd) && ok;
		if (!ok || rename(tmp, session_file))
			unlink(tmp);
	}
	free(text);
}

static int load_session(void)
{
	char *text = slurp(session_file, (size_t)512 << 20);
	if (!text)
		return -1;
	cJSON *s = cJSON_Parse(text);
	free(text);
	const char *sys = jstr(s, "system");
	if (!sys || !cJSON_IsArray(jget(s, "messages"))) {
		cJSON_Delete(s);
		return -1;
	}
	free(system_prompt);
	system_prompt = strdup(sys);
	cJSON_Delete(history);
	history = cJSON_DetachItemFromObjectCaseSensitive(s, "messages");
	snprintf(container_id, sizeof container_id, "%s", or_empty(jstr(s, "container")));
	if (jstr(s, "model") && !model_given)
		cfg.model = strdup(jstr(s, "model"));
	cJSON_Delete(s);
	return 0;
}

static char *load_key(void)
{
	const char *env = getenv("ANTHROPIC_API_KEY");
	if (env && *env)
		return strdup(env);
	char path[PATH_MAX];
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (xdg && *xdg)
		snprintf(path, sizeof path, "%s/claude-g4/api-key", xdg);
	else
		snprintf(path, sizeof path, "%s/.config/claude-g4/api-key", home ? home : ".");
	struct stat sb;
	if (stat(path, &sb) == 0 && (sb.st_mode & 077))
		fprintf(stderr, "claude-g4: warning: other users can read %s; run: chmod 600 %s\n", path, path);
	char *key = slurp(path, 4096);
	if (key)
		trim(key);
	if (key && !*key) {
		free(key);
		key = NULL;
	}
	return key;
}

/* The first run in a terminal: ask for the key, without showing it, and keep
 * it where load_key looks, readable only by its owner. */
static char *ask_key(void)
{
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
		return NULL;
	printf("\nWelcome to Claude on G4 Linux.\n\n"
	       "Claude needs a Claude Console API key: make one at https://console.anthropic.com\n"
	       "(Settings, API keys), then paste it here. It is kept in ~/.config/claude-g4/api-key,\n"
	       "readable only by you.\n\nAPI key: ");
	fflush(stdout);
	struct termios was, quiet;
	int tty = tcgetattr(STDIN_FILENO, &was) == 0;
	if (tty) {
		quiet = was;
		quiet.c_lflag &= ~(tcflag_t)ECHO;
		tcsetattr(STDIN_FILENO, TCSAFLUSH, &quiet);
	}
	char line[1024] = "";
	char *got = fgets(line, sizeof line, stdin);
	if (tty)
		tcsetattr(STDIN_FILENO, TCSAFLUSH, &was);
	printf("\n");
	if (!got)
		return NULL;
	trim(line);
	if (!*line)
		return NULL;

	char dir[PATH_MAX], path[PATH_MAX + 16];
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (xdg && *xdg) {
		mkdir(xdg, 0700);
		snprintf(dir, sizeof dir, "%s/claude-g4", xdg);
	} else {
		snprintf(dir, sizeof dir, "%s/.config", home ? home : ".");
		mkdir(dir, 0700);
		snprintf(dir, sizeof dir, "%s/.config/claude-g4", home ? home : ".");
	}
	mkdir(dir, 0700);
	snprintf(path, sizeof path, "%s/api-key", dir);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd >= 0 && write(fd, line, strlen(line)) == (ssize_t)strlen(line) && write(fd, "\n", 1) == 1) {
		printf("Saved. Starting Claude...\n\n");
	} else {
		fprintf(stderr, "claude-g4: could not save the key in %s (%s): it is used for this session only.\n",
			path, strerror(errno));
	}
	if (fd >= 0)
		close(fd);
	return strdup(line);
}

/* ------------------------------------------------------------------ input */

static char *rl_line;
static int rl_got;

static void rl_handler(char *line)
{
	rl_line = line;
	rl_got = 1;
	rl_callback_handler_remove();
}

/* One line from the terminal through readline. Ctrl-C cancels it. */
static char *read_line(const char *prompt, int *cancelled)
{
	*cancelled = 0;
	rl_line = NULL;
	rl_got = 0;
	interrupted = 0;
	fflush(stdout);
	rl_callback_handler_install(prompt, rl_handler);
	while (!rl_got) {
		fd_set fds;
		FD_ZERO(&fds);
		FD_SET(STDIN_FILENO, &fds);
		if (select(STDIN_FILENO + 1, &fds, NULL, NULL, NULL) < 0) {
			if (errno != EINTR) {
				rl_callback_handler_remove();
				return NULL;
			}
			if (interrupted) {
				interrupted = 0;
				rl_free_line_state();
				rl_callback_sigcleanup();
				rl_callback_handler_remove();
				printf("\n");
				*cancelled = 1;
				return NULL;
			}
			continue;
		}
		rl_callback_read_char();
	}
	return rl_line;
}

/* A message; a line ending in a backslash continues on the next. */
static char *read_message(void)
{
	buf_t msg;
	buf_init(&msg);
	const char *prompt = main_prompt;
	for (;;) {
		int cancelled;
		char *line = read_line(prompt, &cancelled);
		if (cancelled) {
			buf_free(&msg);
			return strdup("");
		}
		if (!line) {
			if (msg.len)
				return buf_steal(&msg);
			buf_free(&msg);
			return NULL;
		}
		size_t n = strlen(line);
		int more = n && line[n - 1] == '\\';
		if (more)
			line[n - 1] = '\0';
		if (msg.len)
			buf_appends(&msg, "\n");
		buf_appends(&msg, line);
		free(line);
		if (!more)
			return buf_steal(&msg);
		prompt = more_prompt;
	}
}

enum { ASK_NO, ASK_YES, ASK_ALWAYS };

static int ask_user(char **feedback)
{
	*feedback = NULL;
	if (!isatty(STDIN_FILENO)) {
		printf("%s  Not run: there is no terminal to ask for approval (--yes allows tools).%s\n", C_YELLOW, C_RESET);
		*feedback = strdup("claude-g4 is running without a terminal, so nothing can be approved.");
		return ASK_NO;
	}
	for (;;) {
		int cancelled;
		char *a = read_line("  Allow? y = yes, n = no, a = always this session, or say what to do instead: ",
				    &cancelled);
		if (cancelled || !a) {
			free(a);
			return ASK_NO;
		}
		trim(a);
		int answer = -1;
		if (!strcasecmp(a, "y") || !strcasecmp(a, "yes"))
			answer = ASK_YES;
		else if (!strcasecmp(a, "a") || !strcasecmp(a, "always"))
			answer = ASK_ALWAYS;
		else if (!strcasecmp(a, "n") || !strcasecmp(a, "no"))
			answer = ASK_NO;
		else if (*a) {
			*feedback = a;
			return ASK_NO;
		}
		free(a);
		if (answer >= 0)
			return answer;
	}
}

/* ------------------------------------------------------------------ tools */

static cJSON *result_block(const char *id, const char *text, int is_error)
{
	cJSON *r = cJSON_CreateObject();
	cJSON_AddStringToObject(r, "type", "tool_result");
	cJSON_AddStringToObject(r, "tool_use_id", or_empty(id));
	cJSON_AddStringToObject(r, "content", text);
	if (is_error)
		cJSON_AddBoolToObject(r, "is_error", 1);
	return r;
}

static cJSON *declined(const char *id, char *feedback)
{
	buf_t b;
	buf_init(&b);
	buf_appends(&b, "The user declined this tool call.");
	if (feedback && *feedback)
		buf_printf(&b, " They said: %s", feedback);
	free(feedback);
	cJSON *r = result_block(id, b.s, 1);
	buf_free(&b);
	return r;
}

static cJSON *run_bash(const cJSON *call)
{
	const char *id = jstr(call, "id");
	const cJSON *in = jget(call, "input");
	if (cJSON_IsTrue(jget(in, "restart"))) {
		bash_stop(&shell);
		printf("%s  (the shell was restarted)%s\n", C_DIM, C_RESET);
		return result_block(id, "The bash session was restarted.", 0);
	}
	const char *cmd = jstr(in, "command");
	if (!cmd || !*cmd)
		return result_block(id, "Error: the bash tool needs a command.", 1);

	end_line();
	ui_lines(cmd, "$ ", C_BOLD, 24);
	if (!opt_yes && !always_bash) {
		char *feedback;
		int a = ask_user(&feedback);
		if (a == ASK_ALWAYS)
			always_bash = 1;
		else if (a != ASK_YES)
			return declined(id, feedback);
	}

	buf_t out;
	buf_init(&out);
	int status = 0;
	int rc = bash_exec(&shell, cmd, bash_timeout, &interrupted, &out, &status);
	char *clean = clean_text(buf_str(&out), out.len);
	buf_free(&out);
	if (*clean)
		ui_lines(clean, "  ", C_DIM, 12);

	buf_t res;
	buf_init(&res);
	buf_appends(&res, clean);
	const char *sep = *clean ? "\n" : "";
	int is_error = 0;
	switch (rc) {
	case BASH_DONE:
		if (status) {
			buf_printf(&res, "%s[exit status %d]", sep, status);
			printf("%s  exit status %d%s\n", C_YELLOW, status, C_RESET);
		} else if (!*clean) {
			buf_appends(&res, "(no output)");
		}
		break;
	case BASH_TIMEOUT:
		buf_printf(&res, "%s[stopped after %d seconds]", sep, bash_timeout);
		printf("%s  stopped after %d seconds%s\n", C_YELLOW, bash_timeout, C_RESET);
		is_error = 1;
		break;
	case BASH_INTERRUPTED:
		buf_printf(&res, "%s[interrupted by the user]", sep);
		printf("%s  interrupted%s\n", C_YELLOW, C_RESET);
		is_error = 1;
		break;
	case BASH_EXITED:
		buf_printf(&res, "%s[the shell exited; the next command starts a new one]", sep);
		break;
	default:
		buf_appends(&res, "Error: the command could not be run.");
		is_error = 1;
	}
	free(clean);
	char *clipped = clip_result(res.s);
	buf_free(&res);
	cJSON *r = result_block(id, clipped, is_error);
	free(clipped);
	return r;
}

static int inside_project(const char *path)
{
	char real[PATH_MAX];
	if (!realpath(path, real)) {
		char dir[PATH_MAX];
		snprintf(dir, sizeof dir, "%s", path);
		char *slash = strrchr(dir, '/');
		if (slash)
			*slash = '\0';
		if (!realpath(dir[0] ? dir : "/", real))
			return 0;
	}
	size_t n = strlen(project);
	return !strncmp(real, project, n) && (real[n] == '/' || real[n] == '\0' || !strcmp(project, "/"));
}

static cJSON *run_editor(const cJSON *call)
{
	const char *id = jstr(call, "id");
	const cJSON *in = jget(call, "input");
	const char *cmd = jstr(in, "command"), *path = jstr(in, "path");
	if (!cmd || !path)
		return result_block(id, "Error: the editor needs a command and a path.", 1);
	int write = editor_is_write(in);

	end_line();
	const char *verb = streq(cmd, "view")        ? "view"
			   : streq(cmd, "create")    ? (access(path, F_OK) ? "create" : "overwrite")
			   : streq(cmd, "insert")    ? "insert into"
			   : streq(cmd, "str_replace") ? "edit"
						       : cmd;
	printf("%s%s%s %s\n", C_BOLD, verb, C_RESET, path);
	if (streq(cmd, "create")) {
		ui_lines(or_empty(jstr(in, "file_text")), "  + ", C_GREEN, 16);
	} else if (streq(cmd, "str_replace")) {
		ui_lines(or_empty(jstr(in, "old_str")), "  - ", C_RED, 16);
		ui_lines(or_empty(jstr(in, "new_str")), "  + ", C_GREEN, 16);
	} else if (streq(cmd, "insert")) {
		const char *text = jstr(in, "insert_text");
		const cJSON *line = jget(in, "insert_line");
		printf("%s  after line %d%s\n", C_DIM, cJSON_IsNumber(line) ? line->valueint : 0, C_RESET);
		ui_lines(text ? text : or_empty(jstr(in, "new_str")), "  + ", C_GREEN, 16);
	}

	int needs_ok = !always_edit && (write || !inside_project(path));
	if (needs_ok && !opt_yes) {
		char *feedback;
		int a = ask_user(&feedback);
		if (a == ASK_ALWAYS)
			always_edit = 1;
		else if (a != ASK_YES)
			return declined(id, feedback);
	}

	int is_error = 0;
	char *res = editor_run(in, VIEW_MAX, &is_error);
	if (is_error)
		printf("%s  %s%s\n", C_RED, res, C_RESET);
	else if (write)
		printf("%s  done%s\n", C_DIM, C_RESET);
	char *clean = clean_text(res, strlen(res));
	free(res);
	cJSON *r = result_block(id, clean, is_error);
	free(clean);
	return r;
}

/* ------------------------------------------------------------- the loop */

static void describe_failure(const api_result *r, const stream_t *st, char *why, size_t n)
{
	if (r->status >= 400) {
		cJSON *e = r->body ? cJSON_Parse(r->body) : NULL;
		const cJSON *err = jget(e, "error");
		const char *type = jstr(err, "type"), *message = jstr(err, "message");
		if (r->status == 401)
			snprintf(why, n, "The API key was refused (401). Check ANTHROPIC_API_KEY or ~/.config/claude-g4/api-key.");
		else
			snprintf(why, n, "API error %ld%s%s%s%s", r->status, type ? " " : "", or_empty(type),
				 message ? ": " : "", or_empty(message));
		cJSON_Delete(e);
	} else if (r->curl_code != CURLE_OK) {
		snprintf(why, n, "Network error: %s",
			 r->curl_error[0] ? r->curl_error : curl_easy_strerror((CURLcode)r->curl_code));
	} else if (st->error_type[0]) {
		snprintf(why, n, "API error during the reply: %s%s%s", st->error_type, st->error_message[0] ? ": " : "",
			 st->error_message);
	} else {
		snprintf(why, n, "The reply stopped before it was complete.");
	}
}

static int sleep_unless_interrupted(long seconds)
{
	for (long ms = seconds * 1000; ms > 0 && !interrupted; ms -= 100)
		usleep(100000);
	return interrupted;
}

enum { REQ_OK, REQ_FAILED, REQ_INTERRUPTED };

static int ask_claude(stream_t *st)
{
	char *body = build_request();
	int result = REQ_FAILED;
	for (int attempt = 0;; attempt++) {
		stream_init(st, &handlers, NULL);
		api_result r;
		if (api_stream(&cfg, body, st, &interrupted, &r) == 0) {
			api_result_free(&r);
			result = REQ_OK;
			break;
		}
		end_thinking();
		end_line();
		if (r.aborted || interrupted) {
			printf("%s(stopped)%s\n", C_YELLOW, C_RESET);
			api_result_free(&r);
			result = REQ_INTERRUPTED;
			break;
		}
		char why[700];
		describe_failure(&r, st, why, sizeof why);
		int transient = r.status == 429 || r.status == 500 || r.status == 502 || r.status == 503 ||
				r.status == 504 || r.status == 529 || r.status == 200 ||
				(r.status == 0 && r.curl_code != CURLE_OK);
		/* Try again only while nothing of the reply has been shown. */
		if (transient && st->nblocks == 0 && attempt < 4) {
			long wait = r.retry_after >= 0 ? r.retry_after : 2L << attempt;
			if (wait > 60)
				wait = 60;
			printf("%s%s Trying again in %ld s.%s\n", C_YELLOW, why, wait, C_RESET);
			api_result_free(&r);
			stream_free(st);
			if (sleep_unless_interrupted(wait)) {
				result = REQ_INTERRUPTED;
				break;
			}
			continue;
		}
		printf("%s%s%s\n", C_RED, why, C_RESET);
		api_result_free(&r);
		break;
	}
	free(body);
	return result;
}

enum { TURN_OK, TURN_FAILED };

/* Ask Claude, run its tool calls, send back the results, until it is done.
 * start is the conversation's length before this turn's user message. */
static int agent_loop(int start)
{
	int resumes = 0;
	for (int step = 0; step < MAX_STEPS; step++) {
		stream_t st;
		int rq = ask_claude(&st);
		end_thinking();
		end_line();
		if (rq != REQ_OK) {
			stream_free(&st);
			return TURN_FAILED;
		}
		used.in += st.input_tokens;
		used.out += st.output_tokens;
		used.cache_read += st.cache_read_tokens;
		used.cache_write += st.cache_write_tokens;
		used.searches += st.web_searches;
		used.fetches += st.web_fetches;
		if (st.container_id[0])
			snprintf(container_id, sizeof container_id, "%s", st.container_id);

		cJSON *raw = stream_content(&st);
		cJSON *content = for_history(raw);
		cJSON_Delete(raw);
		const char *stop = st.stop_reason;

		if (streq(stop, "refusal")) {
			const char *cat = jstr(st.stop_details, "category");
			const char *why = jstr(st.stop_details, "explanation");
			printf("%sClaude declined this request%s%s%s.%s\n", C_YELLOW, cat ? " (" : "", or_empty(cat),
			       cat ? ")" : "", C_RESET);
			if (why)
				printf("%s%s%s\n", C_DIM, why, C_RESET);
			/* Drop the declined reply, and the request too if this turn
			 * had only just begun. */
			if (cJSON_GetArraySize(history) == start + 1)
				truncate_history(start);
			cJSON_Delete(content);
			stream_free(&st);
			return TURN_FAILED;
		}
		if (cJSON_GetArraySize(content) == 0) {
			cJSON_Delete(content);
			stream_free(&st);
			printf("%s(an empty reply)%s\n", C_DIM, C_RESET);
			return TURN_OK;
		}
		add_message("assistant", content); /* the history owns it now */

		if (streq(stop, "pause_turn")) { /* a long server-side step: let it carry on */
			stream_free(&st);
			if (++resumes > MAX_RESUMES) {
				printf("%s(Claude paused many times; say \"continue\" to go on)%s\n", C_YELLOW, C_RESET);
				return TURN_OK;
			}
			continue;
		}

		/* Every tool call gets a result, even when it can't be run, so the
		 * conversation stays valid. */
		cJSON *results = cJSON_CreateArray();
		int calls = 0;
		const cJSON *b;
		cJSON_ArrayForEach(b, content)
		{
			if (!streq(jstr(b, "type"), "tool_use"))
				continue;
			calls++;
			const char *id = jstr(b, "id"), *name = jstr(b, "name");
			cJSON *r;
			if (!streq(stop, "tool_use"))
				r = result_block(id, "This tool call was cut off before it was complete, so it was not run.", 1);
			else if (interrupted)
				r = result_block(id, "Not run: the user stopped this turn.", 1);
			else if (stream_bad_input(&st, id))
				r = result_block(id, "Error: the tool input was not valid JSON, so it was not run.", 1);
			else if (streq(name, "bash"))
				r = run_bash(b);
			else if (streq(name, "str_replace_based_edit_tool"))
				r = run_editor(b);
			else
				r = result_block(id, "Error: there is no tool by that name here.", 1);
			cJSON_AddItemToArray(results, r);
		}
		stream_free(&st);
		if (calls) {
			add_message("user", results);
			if (interrupted) {
				printf("%s(stopped: your next message goes to Claude with the results so far)%s\n", C_YELLOW,
				       C_RESET);
				return TURN_FAILED;
			}
			continue;
		}
		cJSON_Delete(results);
		if (streq(stop, "max_tokens"))
			printf("%s(the reply reached its length limit; say \"continue\" for more)%s\n", C_YELLOW, C_RESET);
		return TURN_OK;
	}
	printf("%s(stopping after %d steps; say \"continue\" to go on)%s\n", C_YELLOW, MAX_STEPS, C_RESET);
	return TURN_OK;
}

static int run_turn(const char *text)
{
	interrupted = 0;
	int start = cJSON_GetArraySize(history);
	add_user_text(text);
	int rc = agent_loop(start);
	save_session();
	return rc;
}

/* ---------------------------------------------------------------- commands */

static void show_cost(void)
{
	printf("This session: %.0f tokens in, %.0f out, %.0f read from the cache, %.0f written to it",
	       used.in, used.out, used.cache_read, used.cache_write);
	if (used.searches)
		printf(", %.0f web searches", used.searches);
	printf(".\n");
	if (strstr(cfg.model, "opus-5-5")) {
		double usd = used.in * 4e-6 + used.out * 20e-6 + used.cache_read * 0.2e-6 + used.cache_write * 5e-6 +
			     used.searches * 0.01;
		printf("About $%.2f at Claude Opus 5.5 prices (an estimate; the Claude Console has the real bill).\n", usd);
	}
}

static void help(void)
{
	printf("Type a message and press Enter; end a line with \\ to continue on the next.\n"
	       "Ctrl-C stops Claude or a running command; Ctrl-D quits.\n"
	       "  /clear           start a new conversation\n"
	       "  /retry           send the conversation again after an error\n"
	       "  /effort LEVEL    low, medium, high, xhigh or max (now %s)\n"
	       "  /thinking        show or hide Claude's thinking summaries\n"
	       "  /yolo            run every tool call without asking (now %s)\n"
	       "  /model ID        switch model (now %s)\n"
	       "  /cost            tokens used and an estimated cost\n"
	       "  /exit            quit (claude-g4 --resume picks up where you left off)\n",
	       cfg.effort, always_bash && always_edit ? "on" : "off", cfg.model);
}

static int command(char *line)
{
	char *arg = strchr(line, ' ');
	if (arg) {
		*arg++ = '\0';
		trim(arg);
	}
	if (streq(line, "/exit") || streq(line, "/quit"))
		return 1;
	if (streq(line, "/help")) {
		help();
	} else if (streq(line, "/clear")) {
		cJSON_Delete(history);
		history = cJSON_CreateArray();
		free(system_prompt);
		system_prompt = build_system_prompt();
		container_id[0] = '\0';
		save_session();
		printf("New conversation.\n");
	} else if (streq(line, "/effort")) {
		const char *e = valid_effort(arg);
		if (e)
			cfg.effort = e;
		else if (arg && *arg)
			printf("Effort is one of low, medium, high, xhigh or max.\n");
		printf("Effort: %s\n", cfg.effort);
	} else if (streq(line, "/thinking")) {
		show_thinking = !show_thinking;
		printf("Thinking summaries %s.\n", show_thinking ? "shown" : "hidden");
	} else if (streq(line, "/yolo")) {
		int on = !(always_bash && always_edit);
		always_bash = always_edit = on;
		printf(on ? "Every tool call now runs without asking.\n" : "Tool calls ask first again.\n");
	} else if (streq(line, "/cost")) {
		show_cost();
	} else if (streq(line, "/retry")) {
		cJSON *last = last_message();
		if (last && streq(jstr(last, "role"), "user")) {
			interrupted = 0;
			agent_loop(cJSON_GetArraySize(history) - 1);
			save_session();
		} else {
			printf("Nothing to send again.\n");
		}
	} else if (streq(line, "/model")) {
		if (arg && *arg) {
			cfg.model = strdup(arg);
			printf("Model: %s. (Thinking from the old model may not carry over.)\n", cfg.model);
		} else {
			printf("Model: %s\n", cfg.model);
		}
	} else {
		printf("No command %s; /help lists them.\n", line);
	}
	return 0;
}

static void repl(void)
{
	printf("%sclaude-g4 %s%s · %s · effort %s\n", C_BOLD, VERSION, C_RESET, cfg.model, cfg.effort);
	printf("%sCommands run in %s once you approve them. /help for help, Ctrl-D to quit.%s\n\n", C_DIM, project,
	       C_RESET);
	for (;;) {
		char *line = read_message();
		if (!line) {
			putchar('\n');
			break;
		}
		trim(line);
		if (!*line) {
			free(line);
			continue;
		}
		add_history(line);
		if (line[0] == '/') {
			int quit = command(line);
			free(line);
			if (quit)
				break;
			continue;
		}
		putchar('\n');
		run_turn(line);
		putchar('\n');
		free(line);
	}
}

/* -------------------------------------------------------------------- main */

static void on_sigint(int sig)
{
	(void)sig;
	interrupted = 1;
}

static void usage(FILE *f)
{
	fprintf(f,
		"usage: claude-g4 [options]\n"
		"  -p, --print PROMPT  answer one prompt, then exit\n"
		"  -y, --yes           run tool calls without asking (careful)\n"
		"  -r, --resume        continue the last conversation\n"
		"  -m, --model ID      the model (default %s)\n"
		"  -e, --effort LEVEL  low, medium, high, xhigh or max (default medium)\n"
		"      --session FILE  where the conversation is saved\n"
		"      --no-web        don't offer web search and web fetch\n"
		"      --version       print the version\n"
		"The API key comes from ANTHROPIC_API_KEY or ~/.config/claude-g4/api-key.\n",
		DEFAULT_MODEL);
}

int main(int argc, char **argv)
{
	static const struct option longs[] = {
		{ "print", required_argument, 0, 'p' },   { "yes", no_argument, 0, 'y' },
		{ "resume", no_argument, 0, 'r' },        { "model", required_argument, 0, 'm' },
		{ "effort", required_argument, 0, 'e' },  { "session", required_argument, 0, 's' },
		{ "no-web", no_argument, 0, 'W' },        { "help", no_argument, 0, 'h' },
		{ "version", no_argument, 0, 'V' },       { 0, 0, 0, 0 },
	};
	const char *prompt = NULL;
	int resume = 0, c;
	while ((c = getopt_long(argc, argv, "p:yrm:e:h", longs, NULL)) != -1) {
		switch (c) {
		case 'p':
			prompt = optarg;
			break;
		case 'y':
			opt_yes = 1;
			break;
		case 'r':
			resume = 1;
			break;
		case 'm':
			cfg.model = optarg;
			model_given = 1;
			break;
		case 'e':
			if (!(cfg.effort = valid_effort(optarg))) {
				fprintf(stderr, "claude-g4: effort is one of low, medium, high, xhigh or max\n");
				return 2;
			}
			break;
		case 's':
			snprintf(session_file, sizeof session_file, "%s", optarg);
			break;
		case 'W':
			cfg.web = 0;
			break;
		case 'V':
			printf("claude-g4 %s\n", VERSION);
			return 0;
		case 'h':
			usage(stdout);
			return 0;
		default:
			usage(stderr);
			return 2;
		}
	}
	if (optind < argc) {
		usage(stderr);
		return 2;
	}

	ui_init();
	char *key = load_key();
	if (!key)
		key = ask_key();
	if (!key) {
		fprintf(stderr, "claude-g4: no API key. Put a Claude Console API key in ~/.config/claude-g4/api-key\n"
				"(then chmod 600 it), or set ANTHROPIC_API_KEY.\n");
		/* Opened from the Dock: keep the window up long enough to read this. */
		if (isatty(STDIN_FILENO) && isatty(STDERR_FILENO)) {
			fprintf(stderr, "\nPress Return to close.");
			getchar();
		}
		return 1;
	}
	cfg.key = key;
	const char *base = getenv("ANTHROPIC_BASE_URL");
	if (base && *base)
		cfg.base_url = base;
	if (!getcwd(project, sizeof project))
		snprintf(project, sizeof project, "/");
	if (!session_file[0])
		default_session_file();
	srandom((unsigned)time(NULL) ^ ((unsigned)getpid() << 16));

	if (*C_BOLD) {
		snprintf(main_prompt, sizeof main_prompt, "\001%s%s\002> \001%s\002", C_BOLD, C_CYAN, C_RESET);
		snprintf(more_prompt, sizeof more_prompt, "\001%s\002. \001%s\002", C_DIM, C_RESET);
	} else {
		snprintf(main_prompt, sizeof main_prompt, "> ");
		snprintf(more_prompt, sizeof more_prompt, ". ");
	}

	curl_global_init(CURL_GLOBAL_DEFAULT);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_sigint; /* no SA_RESTART: waits wake up on Ctrl-C */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	rl_catch_signals = 0;
	bash_init(&shell);

	history = cJSON_CreateArray();
	if (resume) {
		if (load_session()) {
			fprintf(stderr, "claude-g4: no saved conversation at %s\n", session_file);
			return 1;
		}
	} else {
		system_prompt = build_system_prompt();
	}

	int rc = 0;
	if (prompt)
		rc = run_turn(prompt) == TURN_OK ? 0 : 1;
	else
		repl();

	bash_stop(&shell);
	cJSON_Delete(history);
	free(system_prompt);
	memset(key, 0, strlen(key));
	free(key);
	curl_global_cleanup();
	return rc;
}
