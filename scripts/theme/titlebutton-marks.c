/* SPDX-License-Identifier: GPL-2.0-or-later */
/* titlebutton-marks: the marks g4-wm draws on its traffic lights while the pointer is over them (x, - and +,
 * as apps/wm/frame.c's draw_button draws them), as 12x12 pictures for the GTK theme's header-bar window
 * buttons (branding/desktop/theme/gtk-3.0/assets): a program that draws its own title bar shows the same.
 *   cc -O2 -o titlebutton-marks titlebutton-marks.c $(pkg-config --cflags --libs cairo) -lm
 *   ./titlebutton-marks branding/desktop/theme/gtk-3.0/assets */
#include <cairo.h>
#include <stdio.h>

#define BTN_D 12   /* g4-wm's wm.h */

int main(int argc, char **argv)
{
	static const char *names[3] = {"titlebutton-close.png", "titlebutton-minimize.png", "titlebutton-maximize.png"};
	static const unsigned mark[3] = {0x680804, 0x854e00, 0x00580c};   /* frame.c's btn_mark */
	const char *dir = argc > 1 ? argv[1] : ".";
	for (int b = 0; b < 3; b++) {
		cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, BTN_D, BTN_D);
		cairo_t *cr = cairo_create(s);
		double x = BTN_D / 2.0, y = BTN_D / 2.0;   /* (g4-wm's middles are whole pixels too) */
		cairo_set_source_rgb(cr, ((mark[b] >> 16) & 0xff) / 255.0, ((mark[b] >> 8) & 0xff) / 255.0, (mark[b] & 0xff) / 255.0);
		cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
		cairo_set_line_width(cr, 1.3);
		if (b == 0) {
			double d = 2.4;
			cairo_move_to(cr, x - d, y - d);
			cairo_line_to(cr, x + d, y + d);
			cairo_move_to(cr, x + d, y - d);
			cairo_line_to(cr, x - d, y + d);
		} else if (b == 1) {
			cairo_move_to(cr, x - 3.2, y);
			cairo_line_to(cr, x + 3.2, y);
		} else {
			cairo_move_to(cr, x - 3.1, y);
			cairo_line_to(cr, x + 3.1, y);
			cairo_move_to(cr, x, y - 3.1);
			cairo_line_to(cr, x, y + 3.1);
		}
		cairo_stroke(cr);
		cairo_destroy(cr);
		char path[4096];
		snprintf(path, sizeof path, "%s/%s", dir, names[b]);
		if (cairo_surface_write_to_png(s, path) != CAIRO_STATUS_SUCCESS) {
			fprintf(stderr, "titlebutton-marks: couldn't write %s\n", path);
			return 1;
		}
		cairo_surface_destroy(s);
		printf("%s\n", path);
	}
	return 0;
}
