/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

/*
 * Makes a UF2 file from a firmware image for the RP2350.
 *
 * The USB bootloader of the chip looks like a USB drive. To install the
 * firmware, copy the UF2 file to this drive.
 *
 * The program also completes the block in the image that describes the
 * firmware (RP2350 data sheet, section 5.9). It writes the size and the
 * SHA-256 hash of the image. The bootrom checks the hash. So it does not start
 * a firmware after an incomplete installation.
 */


#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FLASH_BASE      0x10000000
#define FLASH_SIZE      (16 * 1024 * 1024)
#define PAYLOAD_SIZE    256

#define UF2_MAGIC_START0    0x0a324655
#define UF2_MAGIC_START1    0x9e5d5157
#define UF2_MAGIC_END       0x0ab16f30
#define UF2_FLAG_FAMILY_ID  0x00002000

/* UF2 family ID "absolute": the bootrom writes to the addresses in the file
 * and ignores partitions */
#define UF2_FAMILY_ABSOLUTE 0xe48bff57

/* The bootrom searches this many bytes of the image for the block. A block is
 * a list of items. The first byte of an item is its type. */
#define BLOCK_SEARCH_SIZE   4096
#define BLOCK_MARKER_START  0xffffded3
#define ITEM_LOAD_MAP       0x06
#define ITEM_HASH_DEF       0x47
#define ITEM_HASH_VALUE     0x4b
#define ITEM_LAST           0xff

#define SHA256_SIZE         32

static uint32_t ror(uint32_t x, int n)
{
    return x >> n | x << (32 - n);
}

/*
 * Updates a SHA-256 state with a chunk of 64 bytes.
 *
 * state: the state
 * p:     the 64 bytes
 */
static void sha256_chunk(uint32_t state[8], const uint8_t *p)
{
    static const uint32_t k[64] =
    {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
        0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
        0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
        0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
        0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
    };
    uint32_t w[64], s[8];

    for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[i*4] << 24 | p[i*4+1] << 16 | p[i*4+2] << 8 | p[i*4+3];
    for (int i = 16; i < 64; ++i)
        w[i] = w[i-16] + w[i-7] +
               (ror(w[i-15], 7) ^ ror(w[i-15], 18) ^ w[i-15] >> 3) +
               (ror(w[i-2], 17) ^ ror(w[i-2], 19) ^ w[i-2] >> 10);

    memcpy(s, state, sizeof(s));
    for (int i = 0; i < 64; ++i)
    {
        uint32_t t1 = s[7] + (ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25)) +
                      ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
        uint32_t t2 = (ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22)) +
                      ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));
        memmove(&s[1], &s[0], 7 * sizeof(s[0]));
        s[4] += t1;
        s[0] = t1 + t2;
    }
    for (int i = 0; i < 8; ++i)
        state[i] += s[i];
}

static void sha256(const uint8_t *data, size_t size, uint8_t digest[SHA256_SIZE])
{
    uint32_t state[8] =
    {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
    };
    uint8_t end[128] = { 0 };
    size_t rest = size % 64;
    size_t end_size = rest < 56 ? 64 : 128;

    for (size_t i = 0; i + 64 <= size; i += 64)
        sha256_chunk(state, data + i);

    memcpy(end, data + size - rest, rest);
    end[rest] = 0x80;
    for (int i = 0; i < 8; ++i)
        end[end_size - 1 - i] = (uint64_t)size * 8 >> (8 * i);
    for (size_t i = 0; i < end_size; i += 64)
        sha256_chunk(state, end + i);

    for (int i = 0; i < SHA256_SIZE; ++i)
        digest[i] = state[i / 4] >> (24 - i % 4 * 8);
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = value;
    p[1] = value >> 8;
    p[2] = value >> 16;
    p[3] = value >> 24;
}

/*
 * Completes the block that describes the firmware, see crt0-rp2350.S.
 *
 * 1. Find the block at the start of the image.
 * 2. Set the size of the image in the load map. The load map is an item that
 *    lists the parts of the image that the hash covers.
 * 3. Calculate the hash of these parts and of the block itself, up to the hash
 *    item. Store the hash in the hash item.
 *
 * Returns false if the block is missing or has an unexpected format.
 */
static bool complete_block(uint8_t *image, size_t size)
{
    static uint8_t hashed[FLASH_SIZE + BLOCK_SEARCH_SIZE];
    size_t hashed_size = 0, block = 0, block_words = 0;

    while (block + 4 <= size && block < BLOCK_SEARCH_SIZE &&
           get32(image + block) != BLOCK_MARKER_START)
        block += 4;

    for (size_t pos = block + 4; pos + 4 <= size && pos < BLOCK_SEARCH_SIZE; )
    {
        uint8_t *item = image + pos;
        size_t words = item[0] & 0x80 ? item[1] | item[2] << 8 : item[1];

        if (item[0] == ITEM_LAST || words == 0 || pos + words * 4 > size)
            return false;

        if (item[0] == ITEM_LOAD_MAP)
        {
            for (int i = 0; i < item[3]; ++i)
            {
                uint8_t *entry = item + 4 + i * 12;
                size_t start = get32(entry + 4) - FLASH_BASE;
                if (i == item[3] - 1 && start < size)
                    put32(entry + 8, size - start);
                size_t count = get32(entry + 8);
                if (start > size || count > size - start ||
                    hashed_size + count > FLASH_SIZE)
                    return false;
                memcpy(hashed + hashed_size, image + start, count);
                hashed_size += count;
            }
        }
        else if (item[0] == ITEM_HASH_DEF)
        {
            block_words = item[4] | item[5] << 8;
        }
        else if (item[0] == ITEM_HASH_VALUE)
        {
            if (hashed_size == 0 || block_words == 0 ||
                block_words * 4 > BLOCK_SEARCH_SIZE ||
                words != 1 + SHA256_SIZE / 4)
                return false;
            memcpy(hashed + hashed_size, image + block, block_words * 4);
            sha256(hashed, hashed_size + block_words * 4, item + 4);
            return true;
        }
        pos += words * 4;
    }
    return false;
}

int main(int argc, char *argv[])
{
    if (argc != 3)
    {
        fprintf(stderr, "Usage: %s <input.bin> <output.uf2>\n", argv[0]);
        return 1;
    }

    FILE *in = fopen(argv[1], "rb");
    if (!in)
    {
        perror(argv[1]);
        return 1;
    }

    static uint8_t image[FLASH_SIZE + 4];
    size_t size = fread(image, 1, FLASH_SIZE + 1, in);
    int error = ferror(in);
    fclose(in);

    if (error || size == 0 || size > FLASH_SIZE)
    {
        fprintf(stderr, "%s: read error, empty, or larger than the flash\n",
                argv[1]);
        return 1;
    }

    size = (size + 3) & ~(size_t)3;
    if (!complete_block(image, size))
    {
        fprintf(stderr, "%s: no block with a load map and a hash\n", argv[1]);
        return 1;
    }

    FILE *out = fopen(argv[2], "wb");
    if (!out)
    {
        perror(argv[2]);
        return 1;
    }

    uint32_t blocks = (size + PAYLOAD_SIZE - 1) / PAYLOAD_SIZE;
    for (uint32_t i = 0; i < blocks; ++i)
    {
        size_t offset = i * PAYLOAD_SIZE;
        size_t count = size - offset < PAYLOAD_SIZE ? size - offset : PAYLOAD_SIZE;
        uint8_t block[512] = { 0 };

        put32(block + 0, UF2_MAGIC_START0);
        put32(block + 4, UF2_MAGIC_START1);
        put32(block + 8, UF2_FLAG_FAMILY_ID);
        put32(block + 12, FLASH_BASE + offset);
        put32(block + 16, PAYLOAD_SIZE);
        put32(block + 20, i);
        put32(block + 24, blocks);
        put32(block + 28, UF2_FAMILY_ABSOLUTE);
        memcpy(block + 32, image + offset, count);
        put32(block + 508, UF2_MAGIC_END);

        if (fwrite(block, sizeof(block), 1, out) != 1)
        {
            perror(argv[2]);
            fclose(out);
            remove(argv[2]);
            return 1;
        }
    }

    if (fclose(out) != 0)
    {
        perror(argv[2]);
        remove(argv[2]);
        return 1;
    }

    return 0;
}
