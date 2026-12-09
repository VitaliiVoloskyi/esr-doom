//
// esr-doom: WAD file class for an IWAD that is already in addressable
// memory, such as a flash partition mapped with esp_partition_mmap().
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// The platform sets DG_wad_data / DG_wad_length / DG_wad_name before
// doomgeneric_Create(). Opening a file with that name returns a wad_file_t
// whose `mapped` pointer is the data itself, so W_CacheLumpNum() hands out
// pointers into flash instead of copying lumps into the zone heap.
//
// tools/pack_wad.py aligns every lump to 4 bytes, so the engine's 16/32-bit
// reads from lump data are aligned (required on Xtensa).
//

#ifdef DG_MEMORY_WAD

#include <string.h>
#include <strings.h>

#include "doomtype.h"
#include "m_misc.h"
#include "w_file.h"
#include "z_zone.h"

const byte *DG_wad_data = NULL;
unsigned int DG_wad_length = 0;
const char *DG_wad_name = NULL;

extern wad_file_class_t memory_wad_file;

static const char *BaseName(const char *path)
{
    const char *slash = strrchr(path, '/');

    return slash != NULL ? slash + 1 : path;
}

boolean DG_MemoryWadHas(const char *name)
{
    return DG_wad_data != NULL && DG_wad_name != NULL
        && !strcasecmp(BaseName(name), DG_wad_name);
}

static wad_file_t *W_Memory_OpenFile(char *path)
{
    wad_file_t *result;

    if (!DG_MemoryWadHas(path))
    {
        return NULL;
    }

    result = Z_Malloc(sizeof(wad_file_t), PU_STATIC, 0);
    result->file_class = &memory_wad_file;
    result->mapped = (byte *) DG_wad_data;
    result->length = DG_wad_length;

    return result;
}

static void W_Memory_CloseFile(wad_file_t *wad)
{
    Z_Free(wad);
}

static size_t W_Memory_Read(wad_file_t *wad, unsigned int offset,
                            void *buffer, size_t buffer_len)
{
    if (offset >= wad->length)
    {
        return 0;
    }

    if (buffer_len > wad->length - offset)
    {
        buffer_len = wad->length - offset;
    }

    memcpy(buffer, wad->mapped + offset, buffer_len);

    return buffer_len;
}

wad_file_class_t memory_wad_file =
{
    W_Memory_OpenFile,
    W_Memory_CloseFile,
    W_Memory_Read,
};

#endif /* DG_MEMORY_WAD */
