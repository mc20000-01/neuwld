/* Regression test: a character the primary face lacks must be drawn with the
 * configured fallback family, not as .notdef, and the runs must add up to the
 * same advance as the whole string. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../pixman.h"
#include "../wld.h"

#define PRIMARY_FONT "monospace 10"
#define FALLBACK_FAMILY "Symbols Nerd Font Mono"
#define WIDTH 96
#define HEIGHT 40

struct render {
	uint32_t advance;
	uint8_t *pixels;
	size_t bytes;
};

static FcCharSet *
matched_charset(const char *family)
{
	FcPattern *pattern, *match;
	FcResult result;
	FcCharSet *charset = NULL, *copy = NULL;

	pattern = FcNameParse((const FcChar8 *)family);
	if (!pattern)
		return NULL;
	FcConfigSubstitute(NULL, pattern, FcMatchPattern);
	FcDefaultSubstitute(pattern);
	match = FcFontMatch(NULL, pattern, &result);
	FcPatternDestroy(pattern);
	if (!match)
		return NULL;
	if (FcPatternGetCharSet(match, FC_CHARSET, 0, &charset) == FcResultMatch)
		copy = FcCharSetCopy(charset);
	FcPatternDestroy(match);
	return copy;
}

/* Lowest non-ASCII character the fallback covers and the primary does not, or
 * 0 when the primary already covers everything the fallback has. */
static FcChar32
missing_character(FcCharSet *fallback, FcCharSet *primary)
{
	FcChar32 page, next, map[FC_CHARSET_MAP_SIZE];
	int bit, word;

	for (page = FcCharSetFirstPage(fallback, map, &next);
	     page != FC_CHARSET_DONE;
	     page = FcCharSetNextPage(fallback, map, &next)) {
		for (word = 0; word < FC_CHARSET_MAP_SIZE; ++word) {
			if (!map[word])
				continue;
			for (bit = 0; bit < 32; ++bit) {
				FcChar32 c = page + (FcChar32)(word * 32 + bit);

				if (!(map[word] & (UINT32_C(1) << bit)) || c < 0x80)
					continue;
				if (!FcCharSetHasChar(primary, c))
					return c;
			}
		}
	}
	return 0;
}

static size_t
utf8_encode(FcChar32 c, char out[4])
{
	if (c < 0x80) {
		out[0] = (char)c;
		return 1;
	}
	if (c < 0x800) {
		out[0] = (char)(0xc0 | (c >> 6));
		out[1] = (char)(0x80 | (c & 0x3f));
		return 2;
	}
	if (c < 0x10000) {
		out[0] = (char)(0xe0 | (c >> 12));
		out[1] = (char)(0x80 | ((c >> 6) & 0x3f));
		out[2] = (char)(0x80 | (c & 0x3f));
		return 3;
	}
	out[0] = (char)(0xf0 | (c >> 18));
	out[1] = (char)(0x80 | ((c >> 12) & 0x3f));
	out[2] = (char)(0x80 | ((c >> 6) & 0x3f));
	out[3] = (char)(0x80 | (c & 0x3f));
	return 4;
}

static void
render_text(struct wld_font *font, const char *text, struct render *out)
{
	struct wld_context *context = wld_pixman_create_context();
	struct wld_buffer *buffer;
	struct wld_renderer *renderer;
	struct wld_extents extents = { 0 };

	buffer = wld_create_buffer(context, WIDTH, HEIGHT, WLD_FORMAT_ARGB8888,
	                           WLD_FLAG_MAP);
	renderer = wld_create_renderer(context);
	assert(buffer && renderer);
	assert(wld_set_target_buffer(renderer, buffer));

	wld_fill_rectangle(renderer, 0xff000000, 0, 0, WIDTH, HEIGHT);
	wld_draw_text(renderer, font, 0xffffffff, 4, 28, text, UINT32_MAX,
	              &extents);
	wld_flush(renderer);

	out->bytes = (size_t)buffer->pitch * HEIGHT;
	out->pixels = malloc(out->bytes);
	assert(out->pixels);
	memcpy(out->pixels, buffer->map, out->bytes);
	out->advance = extents.advance;

	wld_destroy_renderer(renderer);
	wld_buffer_unreference(buffer);
}

static size_t
lit_pixels(const struct render *render)
{
	size_t lit = 0, pixels = render->bytes / sizeof(uint32_t);
	const uint32_t *data = (const uint32_t *)render->pixels;

	for (size_t i = 0; i < pixels; ++i) {
		if (data[i] != 0xff000000)
			++lit;
	}
	return lit;
}

int
main(void)
{
	struct wld_font_context *fallback_context, *plain_context;
	struct wld_font *with_fallback, *without_fallback;
	struct render character, plain_character, letter_a, letter_b, mixed;
	FcCharSet *fallback_charset, *primary_charset;
	FcChar32 missing;
	char encoded[4], text[8];
	size_t encoded_length;

	fallback_charset = matched_charset(FALLBACK_FAMILY);
	primary_charset = matched_charset(PRIMARY_FONT);
	if (!fallback_charset || !primary_charset ||
	    !(missing = missing_character(fallback_charset, primary_charset))) {
		fprintf(stderr,
		        "font fallback: no character uncovered by %s, skipped\n",
		        PRIMARY_FONT);
		return 77;
	}

	encoded_length = utf8_encode(missing, encoded);
	memcpy(text, encoded, encoded_length);
	text[encoded_length] = '\0';

	fallback_context = wld_font_create_context();
	wld_font_context_set_fallback(fallback_context, FALLBACK_FAMILY);
	with_fallback = wld_font_open_name(fallback_context, PRIMARY_FONT);

	plain_context = wld_font_create_context();
	wld_font_context_set_fallback(plain_context, NULL);
	without_fallback = wld_font_open_name(plain_context, PRIMARY_FONT);

	assert(with_fallback && without_fallback);

	render_text(with_fallback, text, &character);
	render_text(without_fallback, text, &plain_character);
	render_text(with_fallback, "A", &letter_a);
	render_text(with_fallback, "B", &letter_b);

	/* The fallback face must change what is drawn. Without the fallback this
	 * character comes out as the primary face's .notdef. */
	if (lit_pixels(&character) == 0) {
		fprintf(stderr, "font fallback: fallback glyph drew nothing\n");
		return 1;
	}
	if (character.bytes != plain_character.bytes ||
	    memcmp(character.pixels, plain_character.pixels,
	           character.bytes) == 0) {
		fprintf(stderr,
		        "font fallback: U+%04X rendered the same with and without"
		        " the fallback face\n", (unsigned)missing);
		return 1;
	}
	if (character.advance == 0) {
		fprintf(stderr, "font fallback: fallback glyph has no advance\n");
		return 1;
	}

	/* Mixed runs must advance as the sum of their pieces. */
	text[0] = 'A';
	memcpy(text + 1, encoded, encoded_length);
	text[1 + encoded_length] = 'B';
	text[2 + encoded_length] = '\0';
	render_text(with_fallback, text, &mixed);

	if (mixed.advance != letter_a.advance + character.advance + letter_b.advance) {
		fprintf(stderr,
		        "font fallback: mixed run advanced %u, pieces total %u\n",
		        mixed.advance,
		        letter_a.advance + character.advance + letter_b.advance);
		return 1;
	}

	puts("font fallback: uncovered glyph, mixed runs and disabling passed");

	wld_font_close(with_fallback);
	wld_font_close(without_fallback);
	wld_font_destroy_context(fallback_context);
	wld_font_destroy_context(plain_context);
	free(character.pixels);
	free(plain_character.pixels);
	free(letter_a.pixels);
	free(letter_b.pixels);
	free(mixed.pixels);
	FcCharSetDestroy(fallback_charset);
	FcCharSetDestroy(primary_charset);
	return 0;
}
