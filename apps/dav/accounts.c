/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Internet accounts for Calendar and Contacts, and their passwords.
 *
 * The accounts live in ~/.config/g4linux/accounts.ini, one group each, shared by both
 * programs (an iCloud account added in Calendar can give Contacts its address book
 * too). No password is ever written there. */
#include "dav.h"

#include <string.h>
#ifdef HAVE_LIBSECRET
#include <libsecret/secret.h>
#endif
#ifdef HAVE_KEYCHAIN
#include "kc-client.h"

/* The login keychain (g4linux/keychain), when its service runs: there and nowhere else
 * (it moved account-passwords in at its first unlock). Locked, a password reads as missing. */
static gboolean keychain_ok(void)
{
	return kc_state() >= 0;
}
#endif

static const struct {
	const char *name, *key, *caldav, *carddav, *help;
} providers[PROV_COUNT] = {
	[PROV_ICLOUD] = {"iCloud", "icloud", "https://caldav.icloud.com/", "https://contacts.icloud.com/",
		"iCloud needs an app-specific password: make one at appleid.apple.com, under "
		"Sign-In and Security, then App-Specific Passwords. Your Apple ID's own password won't work here."},
	[PROV_FASTMAIL] = {"Fastmail", "fastmail", "https://caldav.fastmail.com/dav/", "https://carddav.fastmail.com/dav/",
		"Fastmail needs an app password: make one in Fastmail's Settings, under Privacy & Security, "
		"Manage app passwords, with access to Calendars and Contacts (CalDAV/CardDAV)."},
	[PROV_GOOGLE] = {"Google", "google", "https://apidata.googleusercontent.com/caldav/v2/",
		"https://www.googleapis.com/carddav/v1/principals/",
		"Google now accepts only its own sign-in page for calendars and contacts, which G4 Linux "
		"can't offer yet: an app password is usually turned down. Google Workspace accounts that "
		"still allow app passwords may work."},
	[PROV_OTHER] = {"Other CalDAV or CardDAV Account", "other", NULL, NULL, NULL},
};

const char *provider_name(Provider p) { return p < PROV_COUNT ? providers[p].name : "Account"; }
const char *provider_caldav(Provider p) { return p < PROV_COUNT ? providers[p].caldav : NULL; }
const char *provider_carddav(Provider p) { return p < PROV_COUNT ? providers[p].carddav : NULL; }
const char *provider_help(Provider p) { return p < PROV_COUNT ? providers[p].help : NULL; }

static Provider provider_from_key(const char *key)
{
	for (int i = 0; i < PROV_COUNT; i++)
		if (key && !strcmp(key, providers[i].key))
			return i;
	return PROV_OTHER;
}

static char *config_dir(void)
{
	char *dir = g_build_filename(g_get_user_config_dir(), "g4linux", NULL);
	g_mkdir_with_parents(dir, 0700);
	return dir;
}

static char *accounts_path(void)
{
	g_autofree char *dir = config_dir();
	return g_build_filename(dir, "accounts.ini", NULL);
}

Account *account_new(Provider p)
{
	Account *a = g_new0(Account, 1);
	guint32 r = g_random_int();
	a->id = g_strdup_printf("%s-%06x", providers[p < PROV_COUNT ? p : PROV_OTHER].key, r & 0xffffff);
	a->name = g_strdup(p == PROV_OTHER ? "Account" : provider_name(p));
	a->provider = p;
	a->user = g_strdup("");
	a->caldav = g_strdup(provider_caldav(p) ? provider_caldav(p) : "");
	a->carddav = g_strdup(provider_carddav(p) ? provider_carddav(p) : "");
	a->calendars = a->contacts = TRUE;
	a->refresh = 15;
	return a;
}

Account *account_copy(const Account *s)
{
	Account *a = g_new0(Account, 1);
	*a = *s;
	a->id = g_strdup(s->id);
	a->name = g_strdup(s->name);
	a->user = g_strdup(s->user);
	a->caldav = g_strdup(s->caldav);
	a->carddav = g_strdup(s->carddav);
	return a;
}

void account_free(Account *a)
{
	if (!a)
		return;
	g_free(a->id);
	g_free(a->name);
	g_free(a->user);
	g_free(a->caldav);
	g_free(a->carddav);
	g_free(a);
}

Account *account_find(GPtrArray *list, const char *id)
{
	for (guint i = 0; list && id && i < list->len; i++) {
		Account *a = list->pdata[i];
		if (!strcmp(a->id, id))
			return a;
	}
	return NULL;
}

static gboolean key_bool(GKeyFile *k, const char *g, const char *key, gboolean def)
{
	GError *e = NULL;
	gboolean v = g_key_file_get_boolean(k, g, key, &e);
	if (e) {
		g_error_free(e);
		return def;
	}
	return v;
}

GPtrArray *accounts_load(void)
{
	GPtrArray *list = g_ptr_array_new_with_free_func((GDestroyNotify)account_free);
	g_autofree char *path = accounts_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	if (!g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL))
		return list;
	g_auto(GStrv) groups = g_key_file_get_groups(k, NULL);
	for (int i = 0; groups[i]; i++) {
		if (!g_str_has_prefix(groups[i], "Account "))
			continue;
		const char *g = groups[i];
		Account *a = g_new0(Account, 1);
		a->id = g_strdup(g + 8);
		a->name = g_key_file_get_string(k, g, "name", NULL);
		g_autofree char *prov = g_key_file_get_string(k, g, "provider", NULL);
		a->provider = provider_from_key(prov);
		a->user = g_key_file_get_string(k, g, "user", NULL);
		a->caldav = g_key_file_get_string(k, g, "caldav", NULL);
		a->carddav = g_key_file_get_string(k, g, "carddav", NULL);
		a->calendars = key_bool(k, g, "calendars", TRUE);
		a->contacts = key_bool(k, g, "contacts", TRUE);
		a->insecure_ok = key_bool(k, g, "allow-unencrypted", FALSE);
		GError *e = NULL;
		a->refresh = g_key_file_get_integer(k, g, "refresh-minutes", &e);
		if (e) {
			a->refresh = 15;
			g_error_free(e);
		}
		a->refresh = CLAMP(a->refresh, 0, 24 * 60);
		if (!a->name || !*a->name) {
			g_free(a->name);
			a->name = g_strdup(provider_name(a->provider));
		}
		if (!a->user)
			a->user = g_strdup("");
		if (!a->caldav)
			a->caldav = g_strdup("");
		if (!a->carddav)
			a->carddav = g_strdup("");
		g_ptr_array_add(list, a);
	}
	return list;
}

gboolean accounts_save(GPtrArray *list, GError **err)
{
	g_autofree char *path = accounts_path();
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_key_file_set_comment(k, NULL, NULL,
		" G4 Linux's Internet accounts, for Calendar and Contacts. Passwords are kept elsewhere\n"
		" (the keyring, or account-passwords).", NULL);
	for (guint i = 0; i < list->len; i++) {
		Account *a = list->pdata[i];
		g_autofree char *g = g_strconcat("Account ", a->id, NULL);
		g_key_file_set_string(k, g, "name", a->name);
		g_key_file_set_string(k, g, "provider", providers[a->provider].key);
		g_key_file_set_string(k, g, "user", a->user);
		g_key_file_set_string(k, g, "caldav", a->caldav);
		g_key_file_set_string(k, g, "carddav", a->carddav);
		g_key_file_set_boolean(k, g, "calendars", a->calendars);
		g_key_file_set_boolean(k, g, "contacts", a->contacts);
		g_key_file_set_integer(k, g, "refresh-minutes", a->refresh);
		if (a->insecure_ok)
			g_key_file_set_boolean(k, g, "allow-unencrypted", TRUE);
	}
	gsize len;
	g_autofree char *data = g_key_file_to_data(k, &len, NULL);
	return g_file_set_contents_full(path, data, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
}

/* ---- Passwords ---- */

#ifdef HAVE_LIBSECRET
static const SecretSchema schema = {
	.name = "org.g4linux.Account",
	.flags = SECRET_SCHEMA_NONE,
	.attributes = {{"account", SECRET_SCHEMA_ATTRIBUTE_STRING}, {NULL, 0}},
};
static int keyring_works = -1;          /* not tried yet */

/* Only a keyring that's already running: asking the bus to start one could leave us
 * waiting on a prompt to unlock it that nobody sees. */
static gboolean keyring_running(void)
{
	static int known = -1;
	if (known >= 0)
		return known;
	known = 0;
	GDBusConnection *c = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	if (!c)
		return FALSE;
	GVariant *v = g_dbus_connection_call_sync(c, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
						  "NameHasOwner", g_variant_new("(s)", "org.freedesktop.secrets"),
						  G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
	if (v) {
		gboolean b = FALSE;
		g_variant_get(v, "(b)", &b);
		known = b;
		g_variant_unref(v);
	}
	g_object_unref(c);
	return known;
}
#endif

static char *password_file(void)
{
	g_autofree char *dir = config_dir();
	return g_build_filename(dir, "account-passwords", NULL);
}

static GKeyFile *password_file_load(void)
{
	GKeyFile *k = g_key_file_new();
	g_autofree char *path = password_file();
	g_key_file_load_from_file(k, path, G_KEY_FILE_NONE, NULL);
	return k;
}

static gboolean password_file_save(GKeyFile *k, GError **err)
{
	g_autofree char *path = password_file();
	gsize len;
	g_autofree char *data = g_key_file_to_data(k, &len, NULL);
	/* Readable by its owner only, made so before anything is written to it. */
	return g_file_set_contents_full(path, data, len, G_FILE_SET_CONTENTS_CONSISTENT, 0600, err);
}

const char *password_where(void)
{
#ifdef HAVE_KEYCHAIN
	if (keychain_ok())
		return "Passwords are kept with your login passwords (Passwords).";
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_works != 0 && keyring_running())
		return "Passwords are kept in your keyring.";
#endif
	return "Passwords are kept in a file only you can read (~/.config/g4linux/account-passwords). "
	       "It isn't encrypted: anyone who can read your files, or your disk, can read them.";
}

char *password_get(const char *id)
{
#ifdef HAVE_KEYCHAIN
	if (keychain_ok()) {
		char *s = kc_get("account", id, "", NULL);
		char *r = g_strdup(s);
		kc_free_secret(s);
		return r;
	}
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_works != 0 && keyring_running()) {
		GError *e = NULL;
		char *p = secret_password_lookup_sync(&schema, NULL, &e, "account", id, NULL);
		if (e) {
			keyring_works = 0;
			g_error_free(e);
		} else {
			keyring_works = 1;
			if (p) {
				char *out = g_strdup(p);
				secret_password_free(p);
				return out;
			}
		}
	}
#endif
	g_autoptr(GKeyFile) k = password_file_load();
	return g_key_file_get_string(k, "Passwords", id, NULL);
}

gboolean password_set(const char *id, const char *password, GError **err)
{
#ifdef HAVE_KEYCHAIN
	if (keychain_ok()) {
		int r = kc_set("account", id, "", "Calendar and Contacts account", password);
		if (r != KC_OK)
			g_set_error(err, G_IO_ERROR, G_IO_ERROR_FAILED, "The password couldn't be kept: %s.", kc_strerror(r));
		return r == KC_OK;
	}
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_works != 0 && keyring_running()) {
		GError *e = NULL;
		g_autofree char *label = g_strdup_printf("G4 Linux account %s", id);
		if (secret_password_store_sync(&schema, SECRET_COLLECTION_DEFAULT, label, password, NULL, &e,
					       "account", id, NULL)) {
			keyring_works = 1;
			/* Not in the file as well. */
			g_autoptr(GKeyFile) k = password_file_load();
			if (g_key_file_remove_key(k, "Passwords", id, NULL))
				password_file_save(k, NULL);
			return TRUE;
		}
		keyring_works = 0;
		g_clear_error(&e);
	}
#endif
	g_autoptr(GKeyFile) k = password_file_load();
	g_key_file_set_comment(k, NULL, NULL,
		" Passwords for G4 Linux's accounts (Calendar, Contacts). Only you can read this file;\n"
		" it isn't encrypted.", NULL);
	g_key_file_set_string(k, "Passwords", id, password);
	return password_file_save(k, err);
}

void password_forget(const char *id)
{
#ifdef HAVE_KEYCHAIN
	if (keychain_ok()) {
		kc_delete("account", id, "");
		return;
	}
#endif
#ifdef HAVE_LIBSECRET
	if (keyring_works != 0 && keyring_running())
		secret_password_clear_sync(&schema, NULL, NULL, "account", id, NULL);
#endif
	g_autoptr(GKeyFile) k = password_file_load();
	if (g_key_file_remove_key(k, "Passwords", id, NULL))
		password_file_save(k, NULL);
}
