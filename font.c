/* wld: font.c
 *
 * Copyright (c) 2013, 2014 Michael Forney
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#include "wld-private.h"

#include <fontconfig/fcfreetype.h>
#include <math.h>
#include <string.h>

static uint64_t next_glyph_serial;

/* Default face for characters the requested family does not cover. Nerd Font
 * icons in the supplemental planes commonly live only in this font. Callers
 * can pick another family with wld_font_context_set_fallback(). */
#define DEFAULT_FALLBACK_FONT "Symbols Nerd Font Mono"

EXPORT
struct wld_font_context *
wld_font_create_context()
{
	struct wld_font_context *context;

	context = malloc(sizeof *context);

	if (!context)
		goto error0;

	if (FT_Init_FreeType(&context->library) != 0) {
		DEBUG("Failed to initialize FreeType library\n");

		goto error1;
	}

	/* A failed strdup only disables the fallback face. */
	context->fallback = strdup(DEFAULT_FALLBACK_FONT);

	return context;

error1:
	free(context);
error0:
	return NULL;
}

EXPORT
void
wld_font_destroy_context(struct wld_font_context *context)
{
	free(context->fallback);
	FT_Done_FreeType(context->library);
	free(context);
}

EXPORT
void
wld_font_context_set_fallback(struct wld_font_context *context,
                               const char *family)
{
	char *fallback = NULL;

	if (family && family[0] && !(fallback = strdup(family)))
		return;

	free(context->fallback);
	context->fallback = fallback;
}

EXPORT
struct wld_font *
wld_font_open_name(struct wld_font_context *context, const char *name)
{
	FcPattern *pattern, *match;
	FcResult result;

	DEBUG("Opening font with name: %s\n", name);

	pattern = FcNameParse((const FcChar8 *)name);
	if (!pattern) return NULL;
	FcConfigSubstitute(NULL, pattern, FcMatchPattern);
	FcDefaultSubstitute(pattern);

	match = FcFontMatch(NULL, pattern, &result);
	FcPatternDestroy(pattern);

	if (!match)
		return NULL;

	struct wld_font *font = wld_font_open_pattern(context, match);
	FcPatternDestroy(match);
	return font;
}

static struct wld_font *open_pattern(struct wld_font_context *context,
                                     FcPattern *match, bool with_fallback);

EXPORT
struct wld_font *
wld_font_open_pattern(struct wld_font_context *context, FcPattern *match)
{
	return open_pattern(context, match, true);
}

static struct wld_font *
open_pattern(struct wld_font_context *context, FcPattern *match, bool with_fallback)
{
	char *filename;
	struct font *font;
	FcResult result;
	double pixel_size = 12, aspect = 1;

	font = malloc(sizeof *font);

	if (!font)
		goto error0;

	font->context = context;
	font->fallback = NULL;

	result = FcPatternGetString(match, FC_FILE, 0, (FcChar8 **)&filename);

	if (result == FcResultMatch) {
		FT_Error error;

		DEBUG("Loading font file: %s\n", filename);

		int face_index = 0;
		FcPatternGetInteger(match, FC_INDEX, 0, &face_index);
		error = FT_New_Face(context->library, filename, face_index, &font->face);

		if (error == 0)
			goto load_face;
	}

	result = FcPatternGetFTFace(match, FC_FT_FACE, 0, &font->face);

	if (result != FcResultMatch) {
		DEBUG("Couldn't determine font filename or FreeType face\n");
		goto error1;
	}
	if (FT_Reference_Face(font->face) != 0) goto error1;

load_face:
	result = FcPatternGetDouble(match, FC_PIXEL_SIZE, 0, &pixel_size);

	result = FcPatternGetDouble(match, FC_ASPECT, 0, &aspect);

	if (result == FcResultNoMatch)
		aspect = 1.0;
	if (!isfinite(pixel_size) || !isfinite(aspect) || pixel_size <= 0 ||
	    aspect <= 0 || pixel_size > 4096 || pixel_size * aspect > 4096)
		goto error_face;

	if (font->face->face_flags & FT_FACE_FLAG_SCALABLE) {
		FT_F26Dot6 width, height;

		width = (FT_F26Dot6)(pixel_size * 64);
		height = (FT_F26Dot6)(pixel_size * aspect * 64);

		if (FT_Set_Char_Size(font->face, width, height, 0, 0) != 0) goto error_face;
	} else {
		if (FT_Set_Pixel_Sizes(font->face, (unsigned int)pixel_size,
		                      (unsigned int)(pixel_size * aspect)) != 0) goto error_face;
	}

	font->base.ascent = font->face->size->metrics.ascender >> 6;
	font->base.descent = -font->face->size->metrics.descender >> 6;
	font->base.height = font->base.ascent + font->base.descent;
	font->base.max_advance = font->face->size->metrics.max_advance >> 6;

	font->glyphs = calloc(font->face->num_glyphs, sizeof(struct glyph *));
	if (!font->glyphs) goto error_face;

	/* Open the symbol face once, at the same size, so characters outside the
	 * primary face's coverage can still be drawn instead of rendering
	 * .notdef. A missing fallback is not an error. */
	if (with_fallback && font->context->fallback) {
		FcPattern *fallback_pattern, *fallback_match;
		FcResult fallback_result;

		fallback_pattern = FcNameParse(
		    (const FcChar8 *)font->context->fallback);

		if (fallback_pattern) {
			FcPatternAddDouble(fallback_pattern, FC_PIXEL_SIZE, pixel_size);
			FcPatternAddDouble(fallback_pattern, FC_ASPECT, aspect);
			FcConfigSubstitute(NULL, fallback_pattern, FcMatchPattern);
			FcDefaultSubstitute(fallback_pattern);

			fallback_match = FcFontMatch(NULL, fallback_pattern, &fallback_result);
			FcPatternDestroy(fallback_pattern);

			if (fallback_match) {
				struct wld_font *fallback;

				fallback = open_pattern(context, fallback_match, false);
				FcPatternDestroy(fallback_match);

				if (fallback)
					font->fallback = (void *)fallback;
			}
		}
	}

	return &font->base;

error_face:
	FT_Done_Face(font->face);
error1:
	free(font);
error0:
	return NULL;
}

EXPORT
void
wld_font_close(struct wld_font *font_base)
{
	struct font *font = (void *)font_base;

	for (FT_Long i = 0; i < font->face->num_glyphs; ++i) {
		struct glyph *glyph = font->glyphs[i];
		if (!glyph) continue;
		FT_Bitmap_Done(font->context->library, &glyph->bitmap);
		free(glyph);
	}
	free(font->glyphs);
	FT_Done_Face(font->face);
	if (font->fallback)
		wld_font_close(&font->fallback->base);
	free(font);
}

bool
font_ensure_glyph(struct font *font, FT_UInt glyph_index)
{
	if (glyph_index) {
		if (!font->glyphs[glyph_index]) {
			struct glyph *glyph;

			glyph = malloc(sizeof *glyph);

			if (!glyph)
				return false;

			if (FT_Load_Glyph(font->face, glyph_index,
			                  FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0) {
				free(glyph); return false;
			}

			FT_Bitmap_New(&glyph->bitmap);

			if (FT_Bitmap_Copy(font->context->library,
			                   &font->face->glyph->bitmap, &glyph->bitmap) != 0) {
				FT_Bitmap_Done(font->context->library, &glyph->bitmap);
				free(glyph); return false;
			}
			glyph->serial = ++next_glyph_serial;

			glyph->advance = font->face->glyph->metrics.horiAdvance >> 6;
			glyph->x = font->face->glyph->bitmap_left;
			glyph->y = -font->face->glyph->bitmap_top;

			font->glyphs[glyph_index] = glyph;
		}

		return true;
	}

	return false;
}

struct font *
font_choose(struct font *font, uint32_t character)
{
	if (!font || !font->face)
		return font;
	if (FT_Get_Char_Index(font->face, character) != 0)
		return font;
	if (font->fallback && font->fallback->face &&
	    FT_Get_Char_Index(font->fallback->face, character) != 0)
		return font->fallback;
	return font;
}

EXPORT
bool
wld_font_ensure_char(struct wld_font *font_base, uint32_t character)
{
	struct font *font = (void *)font_base;
	struct font *chosen = font_choose(font, character);
	FT_UInt glyph_index;

	glyph_index = FT_Get_Char_Index(chosen->face, character);

	return font_ensure_glyph(chosen, glyph_index);
}

EXPORT
void
wld_font_text_extents_n(struct wld_font *font_base,
                        const char *text, int32_t length,
                        struct wld_extents *extents)
{
	struct font *font = (void *)font_base;
	struct font *chosen;
	int ret;
	uint32_t c;
	FT_UInt glyph_index;

	extents->advance = 0;

	while ((ret = FcUtf8ToUcs4((FcChar8 *)text, &c, length)) > 0 && c != '\0') {
		length -= ret;
		text += ret;
		chosen = font_choose(font, c);
		glyph_index = FT_Get_Char_Index(chosen->face, c);

		if (!font_ensure_glyph(chosen, glyph_index))
			continue;

		extents->advance += chosen->glyphs[glyph_index]->advance;
	}
}
