/* SPDX-License-Identifier: GPL-2.0-or-later */
/* PDFs in Pictures, as Preview shows them: the PDF code is a module of its own
 * (pdf.so, with MuPDF), loaded the first time a PDF is opened, so Pictures is no
 * heavier for someone who only looks at photos. */
#pragma once

#include <gtk/gtk.h>

#define PDF_MODULE_API 1
#define PDF_MODULE_ENTRY "g4_pictures_pdf_module"

typedef struct {
	int api;
	/* A window for the PDF at path (in Markup if markup); FALSE and error if it can't. */
	gboolean (*open)(GtkApplication *app, const char *path, gboolean markup, GError **error);
	gboolean (*has_windows)(void);
} PdfModule;

typedef const PdfModule *(*PdfModuleEntry)(void);

/* Pictures' side (window.c): whether a file is a PDF, and the module, loaded once. */
gboolean is_pdf(const char *path);
const PdfModule *pdf_module(GError **error);
