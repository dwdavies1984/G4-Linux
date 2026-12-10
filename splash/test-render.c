/* Render the splash to PPM files instead of a screen, to see it anywhere:
 *   make test   ->  splash-000.ppm, splash-050.ppm, splash-100.ppm */
#define SPLASH_TEST
#include "velocity-splash.c"

static void save(const char *name)
{
	FILE *f = fopen(name, "wb");
	fprintf(f, "P6\n%d %d\n255\n", W, H);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++) {
			uint32_t v = *(uint32_t *)(fb + (size_t)y * fix.line_length + (size_t)x * 4);
			fputc((v >> 16) & 0xff, f); fputc((v >> 8) & 0xff, f); fputc(v & 0xff, f);
		}
	fclose(f);
}

int main(void)
{
	W = 1024; H = 768; bpp = 32;
	var.red = (struct fb_bitfield){16, 8, 0};
	var.green = (struct fb_bitfield){8, 8, 0};
	var.blue = (struct fb_bitfield){0, 8, 0};
	fix.line_length = W * 4;
	fb = calloc((size_t)W * H, 4);
	rasterise();
	draw_all();
	save("splash-000.ppm");
	draw_columns(0, LW, 0.5 * LW);
	save("splash-050.ppm");
	draw_columns(0, LW, LW + 8.0);
	save("splash-100.ppm");
	return 0;
}
