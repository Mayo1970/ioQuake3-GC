/*
===========================================================================
Copyright (C) 1999-2005 Id Software, Inc.

This file is part of Quake III Arena source code.

Quake III Arena source code is free software; you can redistribute it
and/or modify it under the terms of the GNU General Public License as
published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version.

Quake III Arena source code is distributed in the hope that it will be
useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with Quake III Arena source code; if not, write to the Free Software
Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA  02110-1301  USA
===========================================================================
*/

#include "tr_local.h"

typedef struct gbix {
	unsigned int magic;
	unsigned int len;
} gbix_t;

typedef struct pvr {
	unsigned int magic;
	unsigned int len_file;
	unsigned int type;
	unsigned short width;
	unsigned short height;
} pvr_t;

typedef unsigned int (*pvr_pixel_func_t)(unsigned short color);

enum {
	PVR_PIXEL_TYPE_ARGB1555 = 0,
	PVR_PIXEL_TYPE_RGB565 = 1,
	PVR_PIXEL_TYPE_ARGB4444 = 2
};

enum {
	PVR_IMAGE_TYPE_TWIDDLED = 1,
	PVR_IMAGE_TYPE_TWIDDLED_MM = 2,
	PVR_IMAGE_TYPE_VQ = 3,
	PVR_IMAGE_TYPE_VQ_MM = 4,
	PVR_IMAGE_TYPE_RECTANGULAR = 9,
	PVR_IMAGE_TYPE_RECTANGULAR_MM = 10,
	PVR_IMAGE_TYPE_SMALL_VQ_MM = 17
};

static int log2approx(int x)
{
	switch (x)
	{
		case 8: return 3;
		case 16: return 4;
		case 32: return 5;
		case 64: return 6;
		case 128: return 7;
		case 256: return 8;
		case 512: return 9;
		case 1024: return 10;
		default: return -1;
	}
}

static int pvr_detwiddle(int x, int y, int w, int h)
{
	int wmax, hmax;
	int i, idx = 0;

	wmax = log2approx(w);
	hmax = log2approx(h);

	if (wmax < 0 || hmax < 0)
		return -1;

	for (i = 0; i < 10; i++)
	{
		if (i < wmax && i < hmax)
		{
			idx |= ((y >> i) & 1) << (i * 2 + 0);
			idx |= ((x >> i) & 1) << (i * 2 + 1);
		}
		else if (i < wmax)
		{
			idx |= ((x >> i) & 1) << (i + hmax);
		}
		else if (i < hmax)
		{
			idx |= ((y >> i) & 1) << (i + wmax);
		}
		else
		{
			break;
		}
	}

	return idx;
}

static unsigned int argb1555_to_rgba8888(unsigned short color)
{
	unsigned char r, g, b, a;
	r = ((color >> 10) & 31) << 3;
	g = ((color >> 5) & 31) << 3;
	b = ((color >> 0) & 31) << 3;
	a = ((color >> 15) & 1) * 255;
	return LittleLong((a << 24) | (b << 16) | (g << 8) | r);
}

static unsigned int rgb565_to_rgba8888(unsigned short color)
{
	unsigned char r, g, b, a;
	r = ((color >> 11) & 31) << 3;
	g = ((color >> 5) & 63) << 2;
	b = ((color >> 0) & 31) << 3;
	a = 255;
	return LittleLong((a << 24) | (b << 16) | (g << 8) | r);
}

static unsigned int argb4444_to_rgba8888(unsigned short color)
{
	unsigned char r, g, b, a;
	r = ((color >> 8) & 15) << 4;
	g = ((color >> 4) & 15) << 4;
	b = ((color >> 0) & 15) << 4;
	a = ((color >> 12) & 15) * 17;
	return LittleLong((a << 24) | (b << 16) | (g << 8) | r);
}

static int mm_offset(int w)
{
	switch (w)
	{
		case 1: return 0x00006;
		case 2: return 0x00008;
		case 4: return 0x00010;
		case 8: return 0x00030;
		case 16: return 0x000B0;
		case 32: return 0x002B0;
		case 64: return 0x00AB0;
		case 128: return 0x02AB0;
		case 256: return 0x0AAB0;
		case 512: return 0x2AAB0;
		case 1024: return 0xAAAB0;
		default: return -1;
	}
}

static int mm_offset_vq(int w)
{
	switch (w)
	{
		case 1: return 0x00000;
		case 2: return 0x00001;
		case 4: return 0x00002;
		case 8: return 0x00006;
		case 16: return 0x00016;
		case 32: return 0x00056;
		case 64: return 0x00156;
		case 128: return 0x00556;
		case 256: return 0x01556;
		case 512: return 0x05556;
		case 1024: return 0x15556;
		default: return -1;
	}
}

#define PVR_BAND_ROWS 8
#define PVR_BAND_WIDTH 256

qboolean r_gcPvrAllowDirect;	/* in: the loader may leave the texels in the file buffer */
void *r_gcPvrFile;	/* out: the file that R_PVRBand reads, NULL after a normal load */
qboolean r_gcPvrAlpha;	/* out: that picture has transparent texels */

/* The open picture; its output is 1 << shift times smaller than the file. */
static struct {
	const byte *data;
	const unsigned short *codebook;
	qboolean vq;
	int width, height, shift;
	pvr_pixel_func_t pixel_func;
	int xofs[1024], yofs[1024];
} src;

static qboolean open_source(const pvr_t *pvr, int offset, qboolean vq, qboolean detwiddle, int shift, pvr_pixel_func_t pixel_func)
{
	int scale = vq ? 1 : 0;
	int i;

	if (pvr->width > 1024 || pvr->height > 1024 || offset < (vq ? -2048 : 0))
		return qfalse;
	if (detwiddle && (log2approx(pvr->width) < 0 || log2approx(pvr->height) < 0))
		return qfalse;

	/* The twiddled bits of x and y do not overlap, so the index is a sum of two tables. */
	for (i = 0; i < pvr->width >> scale; i++)
		src.xofs[i] = detwiddle ? pvr_detwiddle(i, 0, pvr->width, pvr->height) : i;
	for (i = 0; i < pvr->height >> scale; i++)
		src.yofs[i] = detwiddle ? pvr_detwiddle(0, i, pvr->width, pvr->height) : i * (pvr->width >> scale);

	src.codebook = (const unsigned short *)(pvr + 1);
	src.data = (const byte *)(pvr + 1) + (vq ? 2048 : 0) + offset;
	src.vq = vq;
	src.width = pvr->width >> shift;
	src.height = pvr->height >> shift;
	src.shift = shift;
	src.pixel_func = pixel_func;
	return qtrue;
}

/* Each output pixel is the average of its texels, so no full-size copy is needed. */
static void read_rows(byte *out, int y, int count)
{
	int shift = src.shift, block = 1 << shift;
	int end = y + count;
	int x, i, j;

	for (; y < end; y++)
	{
		for (x = 0; x < src.width; x++, out += 4)
		{
			unsigned int sum[4] = { 0, 0, 0, 0 };

			for (j = y << shift; j < (y << shift) + block; j++)
			{
				for (i = x << shift; i < (x << shift) + block; i++)
				{
					unsigned short color;
					union { unsigned int rgba; byte c[4]; } pixel;

					if (src.vq)
						color = src.codebook[src.data[src.xofs[i >> 1] + src.yofs[j >> 1]] * 4 + (i & 1) * 2 + (j & 1)];
					else
						color = ((const unsigned short *)src.data)[src.xofs[i] + src.yofs[j]];

					pixel.rgba = src.pixel_func(LittleShort(color));
					sum[0] += pixel.c[0];
					sum[1] += pixel.c[1];
					sum[2] += pixel.c[2];
					sum[3] += pixel.c[3];
				}
			}
			for (i = 0; i < 4; i++)
				out[i] = sum[i] >> (shift * 2);
		}
	}
}

/* Eight RGBA rows from row y, one row of CMPR tiles; valid while r_gcPvrFile is open. */
byte *R_PVRBand(int y)
{
	static byte band[PVR_BAND_WIDTH * PVR_BAND_ROWS * 4];

	read_rows(band, y, MIN(PVR_BAND_ROWS, src.height - y));
	return band;
}

static qboolean can_read_direct(void)
{
	return r_gcPvrAllowDirect && src.width >= 8 && src.height >= 8 && src.width <= PVR_BAND_WIDTH
		&& src.height <= glConfig.maxTextureSize
		&& !(src.width & (src.width - 1)) && !(src.height & (src.height - 1));
}

static qboolean has_alpha(void)
{
	int x, y;

	if (src.pixel_func == rgb565_to_rgba8888)
		return qfalse;
	for (y = 0; y < src.height; y += PVR_BAND_ROWS)
	{
		const byte *band = R_PVRBand(y);
		int texels = src.width * MIN(PVR_BAND_ROWS, src.height - y);

		for (x = 0; x < texels; x++)
			if (band[x * 4 + 3] != 255)
				return qtrue;
	}
	return qfalse;
}

void R_LoadPVR(const char *name, byte **pic, int *width, int *height)
{
	int fullWidth, shift;
	void *buffer;
	byte *ptr;
	pvr_t *pvr;
	int pixel_type, image_type;
	pvr_pixel_func_t pixel_func;
	qboolean opened = qfalse;
	byte *ret = NULL;

	*pic = NULL;
	r_gcPvrFile = NULL;
	if (width)
		*width = 0;
	if (height)
		*height = 0;

	// load the file
	ri.FS_ReadFile((char *)name, &buffer);
	if (!buffer)
		return;

	ptr = (byte *)buffer;

	// skip global index
	if (memcmp(ptr, "GBIX", 4) == 0)
	{
		gbix_t *gbix = (gbix_t *)ptr;
		ptr += sizeof(gbix_t) + LittleLong(gbix->len);
	}

	// check magic identifier
	if (memcmp(ptr, "PVRT", 4) != 0)
		ri.Error(ERR_DROP, "LoadPVR: magic identifier does not match expected (%s)", name);

	// fix up header
	pvr = (pvr_t *)ptr;
	pvr->len_file = LittleLong(pvr->len_file);
	pvr->type = LittleLong(pvr->type);
	pvr->width = LittleShort(pvr->width);
	pvr->height = LittleShort(pvr->height);

	// break out type values
	pixel_type = pvr->type & 0xFF;
	image_type = (pvr->type & 0xFF00) >> 8;

	// get pixel function
	switch (pixel_type)
	{
		case PVR_PIXEL_TYPE_ARGB1555:
		{
			pixel_func = argb1555_to_rgba8888;
			break;
		}
		case PVR_PIXEL_TYPE_RGB565:
		{
			pixel_func = rgb565_to_rgba8888;
			break;
		}
		case PVR_PIXEL_TYPE_ARGB4444:
		{
			pixel_func = argb4444_to_rgba8888;
			break;
		}
		default:
		{
			ri.Error(ERR_DROP, "LoadPVR: unsupported pixel type 0x%02x (%s)", pixel_type, name);
			break;
		}
	}

	fullWidth = pvr->width;
	shift = R_GCImageShift(pvr->width, pvr->height);
	if (shift && (image_type == PVR_IMAGE_TYPE_TWIDDLED_MM || image_type == PVR_IMAGE_TYPE_VQ_MM
		|| image_type == PVR_IMAGE_TYPE_SMALL_VQ_MM) && (pvr->width >> shift) >= 8)
	{
		/* The file already holds this smaller mip level. */
		pvr->width >>= shift;
		pvr->height >>= shift;
		shift = 0;
	}

	// decompress image
	switch (image_type)
	{
		case PVR_IMAGE_TYPE_TWIDDLED:
			opened = open_source(pvr, 0, qfalse, qtrue, shift, pixel_func);
			break;
		case PVR_IMAGE_TYPE_TWIDDLED_MM:
			opened = open_source(pvr, mm_offset(pvr->width), qfalse, qtrue, shift, pixel_func);
			break;
		case PVR_IMAGE_TYPE_VQ:
			opened = open_source(pvr, 0, qtrue, qtrue, shift, pixel_func);
			break;
		case PVR_IMAGE_TYPE_VQ_MM:
			opened = open_source(pvr, mm_offset_vq(pvr->width), qtrue, qtrue, shift, pixel_func);
			break;
		case PVR_IMAGE_TYPE_SMALL_VQ_MM:
		{
			// the code book is shorter than the 256 entries that decode skips
			int entries = fullWidth <= 16 ? 16 : fullWidth == 32 ? 64 : fullWidth == 64 ? 128 : 256;

			opened = open_source(pvr, mm_offset_vq(pvr->width) - (256 - entries) * 8, qtrue, qtrue, shift, pixel_func);
			break;
		}
		case PVR_IMAGE_TYPE_RECTANGULAR:
			opened = open_source(pvr, 0, qfalse, qfalse, shift, pixel_func);
			break;
		case PVR_IMAGE_TYPE_RECTANGULAR_MM:
			opened = open_source(pvr, mm_offset(pvr->width), qfalse, qfalse, shift, pixel_func);
			break;
		default:
			ri.Error(ERR_DROP, "LoadPVR: unsupported image type 0x%02x (%s)", image_type, name);
			break;
	}

	if (opened && can_read_direct())
	{
		/* The caller uploads with R_PVRBand and then frees the file. */
		r_gcPvrFile = buffer;
		r_gcPvrAlpha = has_alpha();
		ret = (byte *)buffer;
	}
	else
	{
		if (opened)
			ret = (byte *)R_IMAGE_MALLOC(src.width * src.height * 4);
		if (ret)
			read_rows(ret, 0, src.height);
		ri.FS_FreeFile(buffer);
	}

	// something failed
	if (!ret)
		return;

	// return stuff
	*pic = ret;
	if (width)
		*width = src.width;
	if (height)
		*height = src.height;
}
