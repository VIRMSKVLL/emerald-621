#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>

#include "e621_mod.h"
#include "mods/cJSON.h"
#include "text_window.h"
#include "main.h"
#include "battle.h"
#include "battle_anim.h"
#include "data.h"
#include "constants/species.h"
#include "sprite.h"
#include "palette.h"
#include "gba/io_reg.h"
#include <stdbool.h>
#include <sys/stat.h>

#include "main.h"
#include "battle.h"
#include "pokemon.h"
#include "data.h"


// ---------------------------------------------------------------------------
// Configuration (Auto-created as e621_config.txt on first run)
// ---------------------------------------------------------------------------
static char sBgTags[256] = "rating:e+wallpaper+-animated";
static char sSpriteTags[256] = "solo+-comic+rating:e+score:>30+-animated+simple_background+-model_sheet";

static void LoadOrCreateConfig(void)
{
    FILE *f = fopen("e621_config.txt", "r");
    if (!f)
    {
        f = fopen("e621_config.txt", "w");
        if (f)
        {
            fprintf(f, "# e621 Tag Configuration (use + instead of spaces)\n");
            fprintf(f, "bg_tags=%s\n", sBgTags);
            fprintf(f, "sprite_tags=%s\n", sSpriteTags);
            fclose(f);
        }
        return;
    }

    char line[512];
    while (fgets(line, sizeof(line), f))
    {
        if (line[0] == '#' || line[0] == '\n') continue;
        line[strcspn(line, "\r\n")] = 0;
        if (strncmp(line, "bg_tags=", 8) == 0)
            snprintf(sBgTags, sizeof(sBgTags), "%s", line + 8);
        else if (strncmp(line, "sprite_tags=", 12) == 0)
            snprintf(sSpriteTags, sizeof(sSpriteTags), "%s", line + 12);
    }
    fclose(f);
}

// ---------------------------------------------------------------------------
// libcurl Memory Buffer Helpers
// ---------------------------------------------------------------------------
struct MemBuffer {
    unsigned char *data;
    size_t size;
};

static size_t WriteMemCallback(void *contents, size_t size, size_t nmemb, void *userp)
{
    size_t realsize = size * nmemb;
    struct MemBuffer *mem = (struct MemBuffer *)userp;
    unsigned char *ptr = realloc(mem->data, mem->size + realsize + 1);
    if (!ptr) return 0;
    mem->data = ptr;
    memcpy(&(mem->data[mem->size]), contents, realsize);
    mem->size += realsize;
    mem->data[mem->size] = 0;
    return realsize;
}

static SDL_mutex *sCurlMutex = NULL;
static CURL *sSharedCurl = NULL;

static bool DownloadUrlToMemory(const char *url, struct MemBuffer *out)
{
    if (!url || !sCurlMutex) return false;

    SDL_LockMutex(sCurlMutex);
    if (!sSharedCurl)
        sSharedCurl = curl_easy_init();
    if (!sSharedCurl)
    {
        SDL_UnlockMutex(sCurlMutex);
        return false;
    }

    curl_easy_reset(sSharedCurl);
    out->data = malloc(1);
    out->size = 0;

    curl_easy_setopt(sSharedCurl, CURLOPT_URL, url);
    curl_easy_setopt(sSharedCurl, CURLOPT_USERAGENT, "PokeEmeraldHDMod/1.0 (by local_dev)");
    curl_easy_setopt(sSharedCurl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(sSharedCurl, CURLOPT_WRITEFUNCTION, WriteMemCallback);
    curl_easy_setopt(sSharedCurl, CURLOPT_WRITEDATA, (void *)out);
    curl_easy_setopt(sSharedCurl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(sSharedCurl, CURLOPT_TIMEOUT, 15L);

    CURLcode res = curl_easy_perform(sSharedCurl);
    long httpCode = 0;
    curl_easy_getinfo(sSharedCurl, CURLINFO_RESPONSE_CODE, &httpCode);
    SDL_UnlockMutex(sCurlMutex);

    if (res != CURLE_OK || httpCode != 200 || out->size == 0)
    {
        free(out->data);
        out->data = NULL;
        out->size = 0;
        return false;
    }
    return true;
}



// Flood-fill background cutout seeded from the top-left pixel (0,0)
// Only removes connected background pixels from the borders so white eyes/markings inside the character stay intact!
static void ApplyTopLeftBgCutout(SDL_Surface *rgbaSurf)
{
    if (!rgbaSurf || rgbaSurf->w <= 0 || rgbaSurf->h <= 0) return;

    int w = rgbaSurf->w;
    int h = rgbaSurf->h;
    Uint32 *pixels = (Uint32 *)rgbaSurf->pixels;
    int pitchPixels = rgbaSurf->pitch / 4;

    Uint8 keyR, keyG, keyB, keyA;
    SDL_GetRGBA(pixels[0], rgbaSurf->format, &keyR, &keyG, &keyB, &keyA);

    if (keyA < 128) return;

    Uint8 *visited = calloc((size_t)w * (size_t)h, 1);
    int *queue = malloc((size_t)w * (size_t)h * sizeof(int));
    if (!visited || !queue)
    {
        free(visited);
        free(queue);
        return;
    }

    int head = 0, tail = 0;
    const int tolerance = 28;

    for (int x = 0; x < w; x++)
    {
        int topIdx = x;
        int botIdx = (h - 1) * w + x;
        if (!visited[topIdx]) { visited[topIdx] = 1; queue[tail++] = topIdx; }
        if (!visited[botIdx]) { visited[botIdx] = 1; queue[tail++] = botIdx; }
    }
    for (int y = 0; y < h; y++)
    {
        int leftIdx = y * w;
        int rightIdx = y * w + (w - 1);
        if (!visited[leftIdx])  { visited[leftIdx] = 1;  queue[tail++] = leftIdx; }
        if (!visited[rightIdx]) { visited[rightIdx] = 1; queue[tail++] = rightIdx; }
    }

    while (head < tail)
    {
        int idx = queue[head++];
        int x = idx % w;
        int y = idx / w;

        Uint32 px = pixels[y * pitchPixels + x];
        Uint8 r, g, b, a;
        SDL_GetRGBA(px, rgbaSurf->format, &r, &g, &b, &a);

        int dr = (int)r - (int)keyR;
        int dg = (int)g - (int)keyG;
        int db = (int)b - (int)keyB;
        if (abs(dr) <= tolerance && abs(dg) <= tolerance && abs(db) <= tolerance)
        {
            pixels[y * pitchPixels + x] = SDL_MapRGBA(rgbaSurf->format, r, g, b, 0);

            if (x > 0     && !visited[idx - 1]) { visited[idx - 1] = 1; queue[tail++] = idx - 1; }
            if (x < w - 1 && !visited[idx + 1]) { visited[idx + 1] = 1; queue[tail++] = idx + 1; }
            if (y > 0     && !visited[idx - w]) { visited[idx - w] = 1; queue[tail++] = idx - w; }
            if (y < h - 1 && !visited[idx + w]) { visited[idx + w] = 1; queue[tail++] = idx + w; }
        }
    }

    free(visited);
    free(queue);
}

static SDL_Texture *CreateTextureFromMem(SDL_Renderer *renderer, struct MemBuffer *buf, bool applyCutout)
{
    if (!buf->data || buf->size == 0) return NULL;
    SDL_RWops *rw = SDL_RWFromConstMem(buf->data, (int)buf->size);
    if (!rw) return NULL;
    SDL_Surface *surf = IMG_Load_RW(rw, 1);
    if (!surf)
    {
        printf("[e621] IMG_Load_RW failed: %s\n", IMG_GetError());
        return NULL;
    }

    if (applyCutout)
    {
        SDL_Surface *rgbaSurf = SDL_ConvertSurfaceFormat(surf, SDL_PIXELFORMAT_ARGB8888, 0);
        SDL_FreeSurface(surf);
        if (!rgbaSurf) return NULL;
        ApplyTopLeftBgCutout(rgbaSurf);
        surf = rgbaSurf;
    }

    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_FreeSurface(surf);
    if (tex)
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    return tex;
}


// ---------------------------------------------------------------------------
// Feature 1: Random e621 Background Pool (32 Wallpapers)
// ---------------------------------------------------------------------------
static SDL_Texture *sBgTextures[E621_MAX_BG_COUNT];
static struct MemBuffer sPendingBgBuffers[E621_MAX_BG_COUNT];
static volatile bool sPendingBgReady[E621_MAX_BG_COUNT];
static SDL_mutex *sBgMutex = NULL;
static volatile bool sBgFetching = false;
static int sBgLoadedCount = 0;

static int BgFetchThread(void *data)
{
    (void)data;
    char apiUrl[640];
    snprintf(apiUrl, sizeof(apiUrl),
             "https://" "e621.net" "/posts.json?tags=%s+-webm+-swf+-gif+order:random&limit=%d",
             sBgTags, E621_MAX_BG_COUNT);
    printf("[e621] Fetching backgrounds: %s\n", apiUrl);

    struct MemBuffer jsonBuf = {0};
    if (!DownloadUrlToMemory(apiUrl, &jsonBuf))
    {
        sBgFetching = false;
        return 0;
    }

    cJSON *root = cJSON_Parse((const char *)jsonBuf.data);
    free(jsonBuf.data);
    if (!root)
    {
        sBgFetching = false;
        return 0;
    }

    cJSON *posts = cJSON_IsArray(root) ? root : cJSON_GetObjectItem(root, "posts");
    int count = cJSON_GetArraySize(posts);
    printf("[e621] Parsed %d background posts\n", count);
    if (count > E621_MAX_BG_COUNT) count = E621_MAX_BG_COUNT;

    for (int i = 0; i < count; i++)
    {
        cJSON *post = cJSON_GetArrayItem(posts, i);
        if (!post) continue;

        cJSON *files  = cJSON_GetObjectItem(post, "files");
        cJSON *sample = files ? cJSON_GetObjectItem(files, "sample") : NULL;
        cJSON *orig   = files ? cJSON_GetObjectItem(files, "original") : NULL;
        cJSON *sUrl   = sample ? cJSON_GetObjectItem(sample, "url") : NULL;
        cJSON *oUrl   = orig ? cJSON_GetObjectItem(orig, "url") : NULL;
        cJSON *urlItem = (sUrl && cJSON_IsString(sUrl) && sUrl->valuestring) ? sUrl : oUrl;

        if (!urlItem || !cJSON_IsString(urlItem) || !urlItem->valuestring)
            continue;


        struct MemBuffer imgBuf = {0};
        if (DownloadUrlToMemory(urlItem->valuestring, &imgBuf))
        {
            SDL_LockMutex(sBgMutex);
            if (sPendingBgBuffers[i].data) free(sPendingBgBuffers[i].data);
            sPendingBgBuffers[i] = imgBuf;
            sPendingBgReady[i] = true;
            SDL_UnlockMutex(sBgMutex);
        }
        SDL_Delay(550); // Respect e621 2 req/sec rate limit
    }

    cJSON_Delete(root);
    sBgFetching = false;
    return 0;
}

void E621Mod_RefreshBackgrounds(void)
{
    if (sBgFetching) return;
    sBgFetching = true;
    SDL_Thread *t = SDL_CreateThread(BgFetchThread, "E621BgFetch", NULL);
    if (t) SDL_DetachThread(t);
    else sBgFetching = false;
}

int E621Mod_GetBgCount(void)
{
    return E621_MAX_BG_COUNT;
}

SDL_Texture *E621Mod_GetBgTexture(int index)
{
    if (index < 0 || index >= E621_MAX_BG_COUNT) return NULL;
    return sBgTextures[index];
}


// ---------------------------------------------------------------------------
// Feature 2: Dynamic In-Game Window Frame Border
// ---------------------------------------------------------------------------
static SDL_Texture *sFrameAtlas = NULL;
static u8 sCachedFrameType = 255;

static u32 GbaColorToArgb(u16 c)
{
    u8 r = ((c & 0x1F) * 255) / 31;
    u8 g = (((c >> 5) & 0x1F) * 255) / 31;
    u8 b = (((c >> 10) & 0x1F) * 255) / 31;
    return (0xFFu << 24) | ((u32)r << 16) | ((u32)g << 8) | (u32)b;
}

static void RebuildWindowFrameAtlas(SDL_Renderer *renderer, u8 frameType)
{
    const struct TilesPal *tp = GetWindowFrameTilesPal(frameType);
    if (!tp || !tp->tiles || !tp->pal) return;

    // 9 tiles of 8x8 pixels arranged as a 24x24 3x3 grid
    u32 pixels[24 * 24];
    const u8 *tiles = (const u8 *)tp->tiles;
    const u16 *pal = tp->pal;

    // Tile 4 (the center tile of the 3x3 grid) holds the solid interior textbox background color.
    // Making palette index 0 AND the center tile's fill index transparent cuts out the inner GBA background!
    u8 centerFillIdx = tiles[4 * 32] & 0x0F;

    for (int tileIdx = 0; tileIdx < 9; tileIdx++)
    {
        int gridX = (tileIdx % 3) * 8;
        int gridY = (tileIdx / 3) * 8;
        const u8 *tileData = tiles + (tileIdx * 32);

        for (int y = 0; y < 8; y++)
        {
            for (int x = 0; x < 4; x++)
            {
                u8 byte = tileData[y * 4 + x];
                u8 lo = byte & 0x0F;
                u8 hi = (byte >> 4) & 0x0F;

                pixels[(gridY + y) * 24 + (gridX + x * 2)] =
                (lo == 0 || lo == centerFillIdx) ? 0x00000000u : GbaColorToArgb(pal[lo]);
                pixels[(gridY + y) * 24 + (gridX + x * 2 + 1)] =
                (hi == 0 || hi == centerFillIdx) ? 0x00000000u : GbaColorToArgb(pal[hi]);
            }
        }
    }

    if (sFrameAtlas) SDL_DestroyTexture(sFrameAtlas);
    sFrameAtlas = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                    SDL_TEXTUREACCESS_STATIC, 24, 24);
    if (sFrameAtlas)
    {
        SDL_SetTextureBlendMode(sFrameAtlas, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(sFrameAtlas, SDL_ScaleModeNearest);
        SDL_UpdateTexture(sFrameAtlas, NULL, pixels, 24 * sizeof(u32));
    }
    sCachedFrameType = frameType;
}


void E621Mod_RenderDynamicBorder(SDL_Renderer *renderer, const SDL_Rect *vp)
{
    if (!renderer || !vp || !gSaveBlock2Ptr) return;

    u8 frameType = gSaveBlock2Ptr->optionsWindowFrameType;
    if (frameType != sCachedFrameType || sFrameAtlas == NULL)
        RebuildWindowFrameAtlas(renderer, frameType);

    if (!sFrameAtlas) return;

    // Tile size scaled cleanly to GBA pixel size (8px GBA tile)
    int tileSize = (vp->w / 240) * 8;
    if (tileSize < 8) tileSize = 16;

    SDL_Rect srcTL = {0,  0, 8, 8}, srcT = {8,  0, 8, 8}, srcTR = {16,  0, 8, 8};
    SDL_Rect srcL  = {0,  8, 8, 8},                      srcR  = {16,  8, 8, 8};
    SDL_Rect srcBL = {0, 16, 8, 8}, srcB = {8, 16, 8, 8}, srcBR = {16, 16, 8, 8};

    int leftX   = vp->x - tileSize;
    int rightX  = vp->x + vp->w;
    int topY    = vp->y - tileSize;
    int bottomY = vp->y + vp->h;

    // 4 Corners
    SDL_Rect dstTL = {leftX,  topY,    tileSize, tileSize};
    SDL_Rect dstTR = {rightX, topY,    tileSize, tileSize};
    SDL_Rect dstBL = {leftX,  bottomY, tileSize, tileSize};
    SDL_Rect dstBR = {rightX, bottomY, tileSize, tileSize};
    SDL_RenderCopy(renderer, sFrameAtlas, &srcTL, &dstTL);
    SDL_RenderCopy(renderer, sFrameAtlas, &srcTR, &dstTR);
    SDL_RenderCopy(renderer, sFrameAtlas, &srcBL, &dstBL);
    SDL_RenderCopy(renderer, sFrameAtlas, &srcBR, &dstBR);

    // Top & Bottom tiled edges
    for (int x = vp->x; x < rightX; x += tileSize)
    {
        int w = (x + tileSize > rightX) ? (rightX - x) : tileSize;
        SDL_Rect dstTop = {x, topY, w, tileSize};
        SDL_Rect dstBot = {x, bottomY, w, tileSize};
        SDL_RenderCopy(renderer, sFrameAtlas, &srcT, &dstTop);
        SDL_RenderCopy(renderer, sFrameAtlas, &srcB, &dstBot);
    }

    // Left & Right tiled edges
    for (int y = vp->y; y < bottomY; y += tileSize)
    {
        int h = (y + tileSize > bottomY) ? (bottomY - y) : tileSize;
        SDL_Rect dstLeft  = {leftX, y, tileSize, h};
        SDL_Rect dstRight = {rightX, y, tileSize, h};
        SDL_RenderCopy(renderer, sFrameAtlas, &srcL, &dstLeft);
        SDL_RenderCopy(renderer, sFrameAtlas, &srcR, &dstRight);
    }
}
// ---------------------------------------------------------------------------
// Feature 3: HD e621 Pokémon Battle/Summary/Party Sprite Replacer
// ---------------------------------------------------------------------------
#define MAX_SPRITE_SLOTS 4
#define MAX_UI_SPRITE_SLOTS 8
#define UI_SLOT_BASE MAX_SPRITE_SLOTS
#define TOTAL_SPRITE_SLOTS (MAX_SPRITE_SLOTS + MAX_UI_SPRITE_SLOTS)
#define MAX_MEM_CACHE 96

// Slot 0: Enemy Front, Slot 1: Player Back, Slot 2: Secondary/Double, Slot 3: Summary/UI Mon
// Slots 4+: explicit UI sprites (Pokédex list/info/cry/size, etc.)
struct MonSpriteSlot {
    s32 species;
    u32 seed;
    bool8 isFront;
    bool8 active;
    bool8 fetching;
    SDL_Texture *texture;
    int texW;
    int texH;
    struct MemBuffer pendingImg;
    bool8 pendingReady;
    u32 lastSeenFrame;
    // Explicit UI sprite binding (used by the Pokédex)
    u16 uiSpriteId;
    bool8 uiWasVisible;
    bool8 uiAffine;
    float uiScaleX;
    float uiScaleY;
    s16 uiDrawX;
    s16 uiDrawY;
    // We hide vanilla sprites for HD drawing; remember prior state to restore
    // after OAM is emitted so we never read back our own modifications.
    bool8 uiRestore;
    bool8 uiPrevInvisible;
    u8 uiPrevAffineMode;
    u8 uiPrevMatrixNum;
};

struct CachedMonTexture {
    s32 species;
    u32 seed;
    SDL_Texture *texture;
    int texW;
    int texH;
    u32 lastUsed;
};

static struct MonSpriteSlot sSlots[TOTAL_SPRITE_SLOTS];
static struct CachedMonTexture sTexCache[MAX_MEM_CACHE];
static u32 sRerollSalt = 0;
static SDL_mutex *sSpriteMutex = NULL;
static u32 sFrameCounter = 0;

static u32 GetActiveMonSeed(s32 species, bool8 isFrontPic)
{
    u32 pid = 0;
    if (gMain.inBattle && isFrontPic)
    {
        for (int i = 0; i < PARTY_SIZE; i++)
        {
            if (GetMonData(&gEnemyParty[i], MON_DATA_SPECIES) == species)
            {
                pid = GetMonData(&gEnemyParty[i], MON_DATA_PERSONALITY);
                break;
            }
        }
    }

    if (pid == 0)
    {
        for (int i = 0; i < PARTY_SIZE; i++)
        {
            if (GetMonData(&gPlayerParty[i], MON_DATA_SPECIES) == species)
            {
                pid = GetMonData(&gPlayerParty[i], MON_DATA_PERSONALITY);
                break;
            }
        }
    }

    if (pid == 0)
        pid = (u32)species * 2654435761u;

    return pid ^ sRerollSalt;
}


// Clear any slot references to a texture before destroying it, so a slot can
// never hold a dangling pointer. (sSlots[].texture aliases sTexCache[].texture.)
static void UnaliasTextureFromSlots(SDL_Texture *tex)
{
    if (!tex) return;
    for (int i = 0; i < TOTAL_SPRITE_SLOTS; i++)
    {
        if (sSlots[i].texture == tex)
            sSlots[i].texture = NULL;
    }
}

static void StoreInMemCache(s32 species, u32 seed, SDL_Texture *tex, int w, int h)
{
    if (!tex) return;
    int target = 0;
    u32 oldest = 0xFFFFFFFFu;
    for (int i = 0; i < MAX_MEM_CACHE; i++)
    {
        if (sTexCache[i].species == species && sTexCache[i].seed == seed)
        {
            if (sTexCache[i].texture && sTexCache[i].texture != tex)
            {
                SDL_Texture *old = sTexCache[i].texture;
                UnaliasTextureFromSlots(old);
                SDL_DestroyTexture(old);
            }
            sTexCache[i].texture = tex;
            sTexCache[i].texW = w;
            sTexCache[i].texH = h;
            sTexCache[i].lastUsed = sFrameCounter;
            return;
        }
        if (sTexCache[i].texture == NULL)
        {
            target = i;
            break;
        }
        if (sTexCache[i].lastUsed < oldest)
        {
            oldest = sTexCache[i].lastUsed;
            target = i;
        }
    }
    if (sTexCache[target].texture != NULL)
    {
        SDL_Texture *old = sTexCache[target].texture;
        UnaliasTextureFromSlots(old);
        SDL_DestroyTexture(old);
    }
    sTexCache[target].species = species;
    sTexCache[target].seed = seed;
    sTexCache[target].texture = tex;
    sTexCache[target].texW = w;
    sTexCache[target].texH = h;
    sTexCache[target].lastUsed = sFrameCounter;
}

static bool FindInMemCache(s32 species, u32 seed, SDL_Texture **outTex, int *outW, int *outH)
{
    for (int i = 0; i < MAX_MEM_CACHE; i++)
    {
        if (sTexCache[i].texture != NULL && sTexCache[i].species == species && sTexCache[i].seed == seed)
        {
            sTexCache[i].lastUsed = sFrameCounter;
            *outTex = sTexCache[i].texture;
            *outW = sTexCache[i].texW;
            *outH = sTexCache[i].texH;
            return true;
        }
    }
    return false;
}

static void GetCacheFilePath(const char *tagName, u32 seed, char *outPath, size_t outSize)
{
    mkdir("e621_cache", 0755);
    snprintf(outPath, outSize, "e621_cache/%s_%08x.img", tagName, seed);
}

static bool LoadBufferFromDiskCache(const char *path, struct MemBuffer *out)
{
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024)
    {
        fclose(f);
        return false;
    }
    out->data = malloc((size_t)sz);
    if (!out->data)
    {
        fclose(f);
        return false;
    }
    out->size = fread(out->data, 1, (size_t)sz, f);
    fclose(f);
    if (out->size != (size_t)sz)
    {
        free(out->data);
        out->data = NULL;
        out->size = 0;
        return false;
    }
    return true;
}

static void SaveBufferToDiskCache(const char *path, const struct MemBuffer *buf)
{
    if (!buf || !buf->data || buf->size == 0) return;
    FILE *f = fopen(path, "wb");
    if (!f) return;
    fwrite(buf->data, 1, buf->size, f);
    fclose(f);
}

static void GetSpeciesE621Tag(s32 species, char *out, size_t outSize)
{
    if (species <= 0 || species >= NUM_SPECIES)
    {
        snprintf(out, outSize, "pokemon");
        return;
    }
    const u8 *src = gSpeciesNames[species];
    size_t j = 0;
    for (size_t i = 0; i < POKEMON_NAME_LENGTH && src[i] != 0xFF && j + 1 < outSize; i++)
    {
        u8 c = src[i];
        if (c >= 0xBB && c <= 0xD4)      out[j++] = 'a' + (c - 0xBB);
        else if (c >= 0xD5 && c <= 0xEE) out[j++] = 'a' + (c - 0xD5);
        else if (c >= 0xA1 && c <= 0xAA) out[j++] = '0' + (c - 0xA1);
        else if (c == 0x00)              out[j++] = '_';
        else if (c == 0xAE)              out[j++] = '-';
        else if (c == 0xAD)              out[j++] = '.';
        else if (c == 0xB4)              out[j++] = '\'';
    }
    out[j] = '\0';
    if (j == 0) snprintf(out, outSize, "pokemon");
}

struct SpriteFetchJob {
    int slotIdx;
    s32 species;
    u32 seed;
    bool8 isFront;
};

static int SpriteFetchThread(void *arg)
{
    struct SpriteFetchJob *job = (struct SpriteFetchJob *)arg;
    char tagName[64];
    GetSpeciesE621Tag(job->species, tagName, sizeof(tagName));

    char cachePath[256];
    GetCacheFilePath(tagName, job->seed, cachePath, sizeof(cachePath));

    // 1. Check disk cache first (instant load, zero network delay)
    struct MemBuffer imgBuf = {0};
    if (LoadBufferFromDiskCache(cachePath, &imgBuf))
    {
        SDL_LockMutex(sSpriteMutex);
        if (sSlots[job->slotIdx].species == job->species && sSlots[job->slotIdx].seed == job->seed)
        {
            if (sSlots[job->slotIdx].pendingImg.data)
                free(sSlots[job->slotIdx].pendingImg.data);
            sSlots[job->slotIdx].pendingImg = imgBuf;
            sSlots[job->slotIdx].pendingReady = TRUE;
        }
        else
        {
            free(imgBuf.data);
        }
        sSlots[job->slotIdx].fetching = FALSE;
        SDL_UnlockMutex(sSpriteMutex);
        free(job);
        return 0;
    }

    // 2. Fetch top 20 matching posts and deterministically select one using the Pokémon's personality seed
    char apiUrl[640];
    snprintf(apiUrl, sizeof(apiUrl),
             "https://" "e621.net" "/posts.json?tags=%s+%s+-webm+-swf+-gif+order:score&limit=20",
             tagName, sSpriteTags);
    printf("[e621] Fetching sprite pool: %s (seed %08x)\n", apiUrl, job->seed);

    struct MemBuffer jsonBuf = {0};
    if (DownloadUrlToMemory(apiUrl, &jsonBuf))
    {
        cJSON *root = cJSON_Parse((const char *)jsonBuf.data);
        free(jsonBuf.data);
        if (root)
        {
            cJSON *posts = cJSON_IsArray(root) ? root : cJSON_GetObjectItem(root, "posts");
            int postCount = cJSON_GetArraySize(posts);
            if (postCount > 0)
            {
                int pickIdx = (int)(job->seed % (u32)postCount);
                cJSON *post = cJSON_GetArrayItem(posts, pickIdx);
                cJSON *files = cJSON_GetObjectItem(post, "files");
                cJSON *sample = files ? cJSON_GetObjectItem(files, "sample") : NULL;
                cJSON *orig   = files ? cJSON_GetObjectItem(files, "original") : NULL;
                cJSON *urlItem = (sample && cJSON_IsString(cJSON_GetObjectItem(sample, "url")))
                ? cJSON_GetObjectItem(sample, "url")
                : (orig ? cJSON_GetObjectItem(orig, "url") : NULL);

                if (urlItem && cJSON_IsString(urlItem) && urlItem->valuestring)
                {
                    printf("[e621] Downloading sprite image: %s\n", urlItem->valuestring);
                    if (DownloadUrlToMemory(urlItem->valuestring, &imgBuf))
                    {
                        SaveBufferToDiskCache(cachePath, &imgBuf);
                        SDL_LockMutex(sSpriteMutex);
                        if (sSlots[job->slotIdx].species == job->species && sSlots[job->slotIdx].seed == job->seed)
                        {
                            if (sSlots[job->slotIdx].pendingImg.data)
                                free(sSlots[job->slotIdx].pendingImg.data);
                            sSlots[job->slotIdx].pendingImg = imgBuf;
                            sSlots[job->slotIdx].pendingReady = TRUE;
                        }
                        else
                        {
                            free(imgBuf.data);
                        }
                        SDL_UnlockMutex(sSpriteMutex);
                    }
                }
            }
            cJSON_Delete(root);
        }
    }

    SDL_LockMutex(sSpriteMutex);
    sSlots[job->slotIdx].fetching = FALSE;
    SDL_UnlockMutex(sSpriteMutex);
    free(job);
    return 0;
}

static void TriggerSlotFetch(int slotIdx, s32 species, u32 seed, bool8 isFront)
{
    SDL_LockMutex(sSpriteMutex);

    // Single-flight + no restart for the same asset. Fast scrolling re-creates
    // sprites and re-registers constantly; without this we'd spawn a duplicate
    // fetch thread every time AND clear the current texture/pendingReady.
    if (sSlots[slotIdx].species == species
        && sSlots[slotIdx].seed == seed
        && sSlots[slotIdx].isFront == isFront)
    {
        if (sSlots[slotIdx].fetching || sSlots[slotIdx].texture != NULL)
        {
            sSlots[slotIdx].active = TRUE;
            sSlots[slotIdx].lastSeenFrame = sFrameCounter;
            SDL_UnlockMutex(sSpriteMutex);
            return;
        }
        if (sSlots[slotIdx].pendingReady)
        {
            sSlots[slotIdx].active = TRUE;
            sSlots[slotIdx].lastSeenFrame = sFrameCounter;
            SDL_UnlockMutex(sSpriteMutex);
            return;
        }
    }

    // Only clear current state when actually (re)starting a different fetch;
    // don't blank a usable texture just because the same asset was re-requested.
    if (!(sSlots[slotIdx].species == species && sSlots[slotIdx].seed == seed))
    {
        sSlots[slotIdx].texture = NULL;
        sSlots[slotIdx].pendingReady = FALSE;
    }
    sSlots[slotIdx].species = species;
    sSlots[slotIdx].seed = seed;
    sSlots[slotIdx].isFront = isFront;
    sSlots[slotIdx].active = TRUE;
    sSlots[slotIdx].fetching = TRUE;
    sSlots[slotIdx].lastSeenFrame = sFrameCounter;

    // Instant hit from in-memory texture cache
    SDL_Texture *cachedTex = NULL;
    int cachedW = 0, cachedH = 0;
    if (FindInMemCache(species, seed, &cachedTex, &cachedW, &cachedH))
    {
        sSlots[slotIdx].texture = cachedTex;
        sSlots[slotIdx].texW = cachedW;
        sSlots[slotIdx].texH = cachedH;
        sSlots[slotIdx].fetching = FALSE;
        SDL_UnlockMutex(sSpriteMutex);
        return;
    }
    SDL_UnlockMutex(sSpriteMutex);

    struct SpriteFetchJob *job = malloc(sizeof(struct SpriteFetchJob));
    if (job)
    {
        job->slotIdx = slotIdx;
        job->species = species;
        job->seed = seed;
        job->isFront = isFront;
        SDL_Thread *t = SDL_CreateThread(SpriteFetchThread, "E621SpriteFetch", job);
        if (t) SDL_DetachThread(t);
        else { free(job); sSlots[slotIdx].fetching = FALSE; }
    }
}

void E621Mod_OnLoadMonPic(s32 species, bool8 isFrontPic)
{
    if (species <= 0 || species >= NUM_SPECIES) return;
    int slotIdx = gMain.inBattle ? (isFrontPic ? 0 : 1) : 3;
    u32 seed = GetActiveMonSeed(species, isFrontPic);

    if (sSlots[slotIdx].species == species && sSlots[slotIdx].seed == seed && sSlots[slotIdx].texture != NULL)
    {
        sSlots[slotIdx].active = TRUE;
        sSlots[slotIdx].lastSeenFrame = sFrameCounter;
        return;
    }
    TriggerSlotFetch(slotIdx, species, seed, isFrontPic);
}

void E621Mod_RerollActiveSprites(void)
{
    sRerollSalt += 0x9E3779B9u;
    for (int i = 0; i < MAX_SPRITE_SLOTS; i++)
    {
        if (sSlots[i].active && sSlots[i].species > 0)
        {
            u32 newSeed = GetActiveMonSeed(sSlots[i].species, sSlots[i].isFront);
            TriggerSlotFetch(i, sSlots[i].species, newSeed, sSlots[i].isFront);
        }
    }
}

static void ClearSlot(int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= TOTAL_SPRITE_SLOTS)
        return;
    SDL_LockMutex(sSpriteMutex);
    sSlots[slotIdx].active = FALSE;
    sSlots[slotIdx].texture = NULL;
    sSlots[slotIdx].species = 0;
    sSlots[slotIdx].seed = 0;
    sSlots[slotIdx].uiWasVisible = FALSE;
    sSlots[slotIdx].uiSpriteId = 0xFFFF;
    sSlots[slotIdx].pendingReady = FALSE;
    if (sSlots[slotIdx].pendingImg.data)
    {
        free(sSlots[slotIdx].pendingImg.data);
        sSlots[slotIdx].pendingImg.data = NULL;
        sSlots[slotIdx].pendingImg.size = 0;
    }
    SDL_UnlockMutex(sSpriteMutex);
}

void E621Mod_OnTrainerSpriteDrawn(u8 battler)
{
    u8 position = GetBattlerPosition(battler);

    // A trainer sprite now occupies the battler's sprite slot. Drop the stale
    // HD mon so it is not drawn over (and does not hide) the trainer.
    if (position == B_POSITION_OPPONENT_LEFT)
        ClearSlot(0);
    else if (position == B_POSITION_PLAYER_LEFT)
        ClearSlot(1);
}

void E621Mod_RegisterUiSprite(u16 spriteId, s32 species, bool8 isFront)
{
    if (spriteId >= MAX_SPRITES || species <= 0 || species >= NUM_SPECIES)
        return;

    int target = -1;
    SDL_LockMutex(sSpriteMutex);
    for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
    {
        if (sSlots[i].active && sSlots[i].uiSpriteId == spriteId)
        {
            target = i;
            break;
        }
    }
    if (target < 0)
    {
        for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
        {
            if (!sSlots[i].active)
            {
                target = i;
                break;
            }
        }
    }
    if (target < 0)
    {
        u32 oldest = 0xFFFFFFFFu;
        for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
        {
            if (sSlots[i].lastSeenFrame < oldest)
            {
                oldest = sSlots[i].lastSeenFrame;
                target = i;
            }
        }
    }
    if (target < 0)
    {
        SDL_UnlockMutex(sSpriteMutex);
        return;
    }
    u32 seed = GetActiveMonSeed(species, isFront);
    if (sSlots[target].active && sSlots[target].uiSpriteId == spriteId
        && sSlots[target].species == species && sSlots[target].seed == seed)
    {
        sSlots[target].lastSeenFrame = sFrameCounter;
        SDL_UnlockMutex(sSpriteMutex);
        return;
    }
    sSlots[target].uiSpriteId = spriteId;
    sSlots[target].lastSeenFrame = sFrameCounter;
    SDL_UnlockMutex(sSpriteMutex);

    TriggerSlotFetch(target, species, seed, isFront);
    sSlots[target].uiSpriteId = spriteId;
}

void E621Mod_UnregisterUiSprite(u16 spriteId)
{
    SDL_LockMutex(sSpriteMutex);
    for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
    {
        if (sSlots[i].uiSpriteId == spriteId)
        {
            sSlots[i].active = FALSE;
            sSlots[i].texture = NULL;
            sSlots[i].species = 0;
            sSlots[i].seed = 0;
            sSlots[i].uiWasVisible = FALSE;
            sSlots[i].uiSpriteId = 0xFFFF;
            sSlots[i].pendingReady = FALSE;
            if (sSlots[i].pendingImg.data)
            {
                free(sSlots[i].pendingImg.data);
                sSlots[i].pendingImg.data = NULL;
                sSlots[i].pendingImg.size = 0;
            }
        }
    }
    SDL_UnlockMutex(sSpriteMutex);
}

static void HideVanillaGbaSpriteNonDestructive(struct Sprite *spr)
{
    // Maximum step size (0x7FFF) shrinks the GBA sprite to <1 pixel (invisible)
    // without touching spr->invisible (which the base game uses for Pokeball state)
    gOamMatrices[31].a = 0x7FFF;
    gOamMatrices[31].b = 0;
    gOamMatrices[31].c = 0;
    gOamMatrices[31].d = 0x7FFF;
    spr->oam.affineMode = ST_OAM_AFFINE_NORMAL;
    spr->oam.matrixNum = 31;
}



static bool8 sAnyHdSpriteDrawnThisFrame = FALSE;

bool8 E621Mod_HasActiveSprites(void)
{
    return sAnyHdSpriteDrawnThisFrame;
}

static bool8 IsVanillaSpriteVisible(const struct Sprite *spr, bool8 allowAffineAnim)
{
    if (!spr || !spr->inUse || spr->invisible)
        return FALSE;

    if (!allowAffineAnim && spr->oam.affineMode != ST_OAM_AFFINE_OFF && spr->oam.matrixNum != 31)
        return FALSE;

    return TRUE;
}

static void HideBattleSpriteViaObjWindow(struct Sprite *spr)
{
    // ST_OAM_OBJ_WINDOW makes the GBA PPU skip drawing the sprite's pixels
    // without touching spr->invisible or breaking send-out animations
    spr->oam.objMode = ST_OAM_OBJ_WINDOW;
}

// Stat up/down (and StartMonScrollingBgMask) show BG1 only inside an OBJ-window
// silhouette copied from the original 64x64 battler tiles. HD art is an SDL overlay,
// so that masked effect leaks under the fanart in the wrong shape. Detect that GPU
// setup so we can suppress the vanilla mask and re-apply BG1 onto the HD alpha.
static bool8 IsMonMaskedBg1EffectActive(void)
{
    u16 dispcnt = REG_DISPCNT;
    u16 bldcnt = REG_BLDCNT;
    if (!(dispcnt & DISPCNT_OBJWIN_ON))
        return FALSE;
    if (!(dispcnt & DISPCNT_BG1_ON))
        return FALSE;
    if ((bldcnt & BLDCNT_EFFECT_BLEND) == 0)
        return FALSE;
    if (!(bldcnt & BLDCNT_TGT1_BG1))
        return FALSE;
    // Mon-mask pattern: BG1 is hidden outside the object window
    if (REG_WINOUT & WINOUT_WIN01_BG1)
        return FALSE;
    return TRUE;
}

static void DisableObjWindowInOamNear(s16 gbaX, s16 gbaY)
{
    // DrawFrame reads the OAM buffer built earlier this frame; patch it so the
    // vanilla silhouette stops masking BG1 immediately (gSprites alone is one frame late).
    for (int i = 0; i < 128; i++)
    {
        struct OamData *oam = &((struct OamData *)OAM)[i];
        if (oam->objMode != ST_OAM_OBJ_WINDOW)
            continue;

        int x = (int)oam->x;
        int y = (int)oam->y;
        if (x >= DISPLAY_WIDTH)
            x -= 512;
        if (y >= DISPLAY_HEIGHT)
            y -= 256;

        // OAM x/y are top-left; battler sprite x/y are roughly center of 64x64
        int cx = x + 32;
        int cy = y + 32;
        if (abs(cx - gbaX) <= 40 && abs(cy - gbaY) <= 40)
            oam->affineMode = ST_OAM_AFFINE_ERASE; // disabled non-affine sprite
    }
}

static void SuppressMonMaskWindowsForBattler(struct Sprite *battler, u8 battlerSprId)
{
    // Prefer affine hide over OBJ_WINDOW so this battler is not a window mask source
    battler->oam.objMode = ST_OAM_OBJ_NORMAL;
    HideVanillaGbaSpriteNonDestructive(battler);

    // Hide CreateInvisibleSpriteCopy masks (and any other nearby window sprites)
    for (int i = 0; i < MAX_SPRITES; i++)
    {
        if (i == battlerSprId)
            continue;
        if (!gSprites[i].inUse)
            continue;
        if (gSprites[i].oam.objMode != ST_OAM_OBJ_WINDOW)
            continue;
        if (gSprites[i].oam.shape != SPRITE_SHAPE(64x64)
            || gSprites[i].oam.size != SPRITE_SIZE(64x64))
            continue;
        if (abs(gSprites[i].x - battler->x) > 8 || abs(gSprites[i].y - battler->y) > 8)
            continue;
        // Drop from next BuildOamBuffer; OAM patch below handles this frame
        gSprites[i].invisible = TRUE;
    }

    DisableObjWindowInOamNear(battler->x + battler->x2, battler->y + battler->y2);
}

// Pokedex / other explicitly registered UI sprites. Captures the sprite's
// transform this frame, then hides the vanilla GBA sprite before rasterizing.
//
// IMPORTANT: we read `invisible` / `oam.affineMode` / `oam.matrixNum` BEFORE
// mutating them, and we restore the originals in RestoreUiSlots() after OAM is
// emitted. Without this, a frame reads back our own hiding from last frame
// (invisible=TRUE, affineMode=ST_OAM_AFFINE_NORMAL, matrixNum=31 with a huge
// 0x7FFF scale) and decides the sprite is not visible / is a ~0.01 affine
// sprite, so HD art stops rendering. We never mutate `objMode`, `inUse`, or x/y.
static void PreDrawUiSlots(void)
{
    for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
    {
        struct MonSpriteSlot *slot = &sSlots[i];
        slot->uiWasVisible = FALSE;
        if (!slot->active || slot->texture == NULL)
            continue;
        if (slot->uiSpriteId >= MAX_SPRITES)
            continue;

        struct Sprite *spr = &gSprites[slot->uiSpriteId];
        if (!spr->inUse)
            continue;

        // Read fresh game state. We always restore our own hiding afterwards,
        // so `spr` is not contaminated by our previous frame.
        bool8 visible = !spr->invisible;
        u8 affineMode = spr->oam.affineMode;
        u8 matrixNum = spr->oam.matrixNum;

        slot->uiDrawX = spr->x + spr->x2;
        slot->uiDrawY = spr->y + spr->y2;
        slot->uiAffine = (affineMode != ST_OAM_AFFINE_OFF);
        slot->uiScaleX = 1.0f;
        slot->uiScaleY = 1.0f;

        // Never treat OUR shrink-to-zero matrix (31) as a real affine scale.
        if (slot->uiAffine && matrixNum < OAM_MATRIX_COUNT && matrixNum != 31)
        {
            struct OamMatrix *mat = &gOamMatrices[matrixNum];

            // GBA OAM matrices are screen-to-texture matrices: a/d store the
            // inverse scale. HD drawing needs forward scale, so invert them.
            // Identity is a = d = 0x100.
            slot->uiScaleX = (mat->a != 0) ? (256.0f / (float)mat->a) : 1.0f;
            slot->uiScaleY = (mat->d != 0) ? (256.0f / (float)mat->d) : 1.0f;
            if (slot->uiScaleX < 0.01f) slot->uiScaleX = 0.01f;
            if (slot->uiScaleY < 0.01f) slot->uiScaleY = 0.01f;
        }

        slot->uiWasVisible = visible;
        if (!visible)
            continue;

        sAnyHdSpriteDrawnThisFrame = TRUE;

        // Save originals once, then hide the vanilla sprite. For affine sprites
        // we keep affineMode/matrixNum intact and just hide; for non-affine we
        // use the shrink-to-zero matrix-31 trick. We restore everything after
        // BuildOamBuffer()/LoadOam().
        if (!slot->uiRestore)
        {
            slot->uiPrevInvisible = spr->invisible;
            slot->uiPrevAffineMode = spr->oam.affineMode;
            slot->uiPrevMatrixNum = spr->oam.matrixNum;
            slot->uiRestore = TRUE;
        }

        if (slot->uiAffine)
        {
            spr->invisible = TRUE;
        }
        else
        {
            HideVanillaGbaSpriteNonDestructive(spr);
        }
    }
}

// Undo our own hiding after OAM has been emitted + loaded, so next frame reads
// the game's real sprite state (and the vanilla sprite can render again if the
// game wants it; we re-hide before DrawFrame each frame).
static void RestoreUiSlots(void)
{
    for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
    {
        struct MonSpriteSlot *slot = &sSlots[i];
        if (!slot->uiRestore)
            continue;
        if (slot->uiSpriteId < MAX_SPRITES && gSprites[slot->uiSpriteId].inUse)
        {
            struct Sprite *spr = &gSprites[slot->uiSpriteId];
            spr->invisible = slot->uiPrevInvisible;
            spr->oam.affineMode = slot->uiPrevAffineMode;
            spr->oam.matrixNum = slot->uiPrevMatrixNum;
        }
        slot->uiRestore = FALSE;
    }
}

// Exposed teardown: call when gSprites are reset / sprites freed in bulk so no
// stale registered slot points at a sprite id that no longer exists.
void E621Mod_UnregisterAllUiSprites(void)
{
    if (sSpriteMutex)
        SDL_LockMutex(sSpriteMutex);
    for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
    {
        sSlots[i].active = FALSE;
        sSlots[i].texture = NULL;
        sSlots[i].species = 0;
        sSlots[i].seed = 0;
        sSlots[i].uiWasVisible = FALSE;
        sSlots[i].uiSpriteId = 0xFFFF;
        sSlots[i].uiRestore = FALSE;
        sSlots[i].pendingReady = FALSE;
        if (sSlots[i].pendingImg.data)
        {
            free(sSlots[i].pendingImg.data);
            sSlots[i].pendingImg.data = NULL;
            sSlots[i].pendingImg.size = 0;
        }
    }
    // clear legacy slot-3 too
    sSlots[3].active = FALSE;
    sSlots[3].texture = NULL;
    sSlots[3].pendingReady = FALSE;
    if (sSlots[3].pendingImg.data)
    {
        free(sSlots[3].pendingImg.data);
        sSlots[3].pendingImg.data = NULL;
        sSlots[3].pendingImg.size = 0;
    }
    if (sSpriteMutex)
        SDL_UnlockMutex(sSpriteMutex);
    E621Mod_SetUiSpriteId(0xFFFF);
}

static int GetBattleSafeBottomGba(void)
{
    int safeBottom = 72;
    bool8 found = FALSE;

    for (int battler = 0; battler < MAX_BATTLERS_COUNT; battler++)
    {
        if (GetBattlerSide(battler) != B_SIDE_PLAYER)
            continue;
        u8 healthboxId = gHealthboxSpriteIds[battler];
        if (healthboxId >= MAX_SPRITES || !gSprites[healthboxId].inUse)
            continue;
        int top = gSprites[healthboxId].y + gSprites[healthboxId].centerToCornerVecY;
        if (top > 0 && top < DISPLAY_HEIGHT && (!found || top < safeBottom))
        {
            safeBottom = top;
            found = TRUE;
        }
    }
    return safeBottom;
}

static SDL_Renderer *sRenderer = NULL;
static SDL_Texture *sBg1EffectTex = NULL;
static bool8 sBg1EffectReady = FALSE;
static SDL_Texture *sHdCompositeRT = NULL;
static int sHdCompositeRTW = 0;
static int sHdCompositeRTH = 0;

bool8 E621Mod_NeedsBg1EffectCapture(void)
{
    return sAnyHdSpriteDrawnThisFrame && IsMonMaskedBg1EffectActive();
}

void E621Mod_SetBg1EffectPixels(const u32 *argb240x160)
{
    if (!sRenderer || !argb240x160)
    {
        sBg1EffectReady = FALSE;
        return;
    }

    if (!sBg1EffectTex)
    {
        sBg1EffectTex = SDL_CreateTexture(sRenderer, SDL_PIXELFORMAT_ARGB8888,
                                          SDL_TEXTUREACCESS_STREAMING,
                                          DISPLAY_WIDTH, DISPLAY_HEIGHT);
        if (!sBg1EffectTex)
        {
            sBg1EffectReady = FALSE;
            return;
        }
        SDL_SetTextureBlendMode(sBg1EffectTex, SDL_BLENDMODE_BLEND);
    }

    SDL_UpdateTexture(sBg1EffectTex, NULL, argb240x160, DISPLAY_WIDTH * (int)sizeof(u32));
    sBg1EffectReady = TRUE;
}

static bool8 EnsureHdCompositeRT(SDL_Renderer *renderer, int w, int h)
{
    if (w <= 0 || h <= 0)
        return FALSE;
    if (sHdCompositeRT && sHdCompositeRTW >= w && sHdCompositeRTH >= h)
        return TRUE;

    if (sHdCompositeRT)
        SDL_DestroyTexture(sHdCompositeRT);

    // Grow a bit so we recreate less often as the window is resized
    int allocW = w + 32;
    int allocH = h + 32;
    sHdCompositeRT = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888,
                                       SDL_TEXTUREACCESS_TARGET, allocW, allocH);
    if (!sHdCompositeRT)
    {
        sHdCompositeRTW = sHdCompositeRTH = 0;
        return FALSE;
    }
    SDL_SetTextureBlendMode(sHdCompositeRT, SDL_BLENDMODE_BLEND);
    sHdCompositeRTW = allocW;
    sHdCompositeRTH = allocH;
    return TRUE;
}

void E621Mod_PreDrawFrame(void)
{
    sAnyHdSpriteDrawnThisFrame = FALSE;
    bool8 remaskEffect = IsMonMaskedBg1EffectActive();

    if (gMain.inBattle)
    {
        // Slot 0: Enemy Front Sprite
        u8 enemySprId = gBattlerSpriteIds[B_POSITION_OPPONENT_LEFT];
        if ((sSlots + 0)->active && (sSlots + 0)->texture != NULL && enemySprId < MAX_SPRITES)
        {
            struct Sprite *enemySpr = &gSprites[enemySprId];
            if (enemySpr->inUse && !enemySpr->invisible)
            {
                sAnyHdSpriteDrawnThisFrame = TRUE;
                if (remaskEffect)
                {
                    SuppressMonMaskWindowsForBattler(enemySpr, enemySprId);
                }
                else
                {
                    HideBattleSpriteViaObjWindow(enemySpr);

                    // Also hide any secondary front-animation overlay sprites on the opponent side
                    for (int i = 0; i < MAX_SPRITES; i++)
                    {
                        if (i != enemySprId && gSprites[i].inUse && !gSprites[i].invisible
                            && gSprites[i].oam.shape == SPRITE_SHAPE(64x64)
                            && gSprites[i].oam.size == SPRITE_SIZE(64x64)
                            && abs(gSprites[i].x - enemySpr->x) <= 8
                            && abs(gSprites[i].y - enemySpr->y) <= 8)
                        {
                            HideBattleSpriteViaObjWindow(&gSprites[i]);
                        }
                    }
                }
            }
        }

        // Slot 1: Player Back Sprite
        u8 playerSprId = gBattlerSpriteIds[B_POSITION_PLAYER_LEFT];
        if ((sSlots + 1)->active && (sSlots + 1)->texture != NULL && playerSprId < MAX_SPRITES)
        {
            struct Sprite *playerSpr = &gSprites[playerSprId];
            if (playerSpr->inUse && !playerSpr->invisible)
            {
                sAnyHdSpriteDrawnThisFrame = TRUE;
                if (remaskEffect)
                    SuppressMonMaskWindowsForBattler(playerSpr, playerSprId);
                else
                    HideBattleSpriteViaObjWindow(playerSpr);
            }
        }
    }
    else
    {
        PreDrawUiSlots();

        // Hide UI / Intro / Summary Screen Sprite before DrawFrame rasterizes it
        if ((sSlots + 3)->active && (sSlots + 3)->texture != NULL)
        {
            s16 monX, monY;
            const struct Sprite *uiSpr = NULL;
            if (E621Mod_GetActiveMonUiPos((sSlots + 3)->species, &monX, &monY, &uiSpr) && uiSpr != NULL)
            {
                u8 uiSprId = (u8)(uiSpr - gSprites);
                struct Sprite *spr = &gSprites[uiSprId];
                bool8 isSummaryScreen = (spr->oam.priority == 0 && spr->x == 40);
                if (isSummaryScreen || IsVanillaSpriteVisible(spr, FALSE))
                {
                    sAnyHdSpriteDrawnThisFrame = TRUE;
                    if (isSummaryScreen)
                        spr->invisible = TRUE;
                    else
                        HideVanillaGbaSpriteNonDestructive(spr);
                }
            }
        }

        // OAM was already emitted for this frame. Rebuild it after hiding the
        // vanilla sprites so HD-only sprites do not remain visible underneath.
        BuildOamBuffer();
        LoadOam();
        // Restore sprite state after OAM is emitted so next frame reads the
        // game's real invisible/affine/matrixNum, not our own hiding.
        RestoreUiSlots();
    }
}

static void DrawTextureBottomCenterFitBox(SDL_Renderer *renderer, SDL_Texture *tex, int texW, int texH, SDL_Rect box)
{
    if (!tex || texW <= 0 || texH <= 0) return;
    float scaleX = (float)box.w / (float)texW;
    float scaleY = (float)box.h / (float)texH;
    float scale = (scaleX < scaleY) ? scaleX : scaleY;

    SDL_Rect dst;
    dst.w = (int)(texW * scale);
    dst.h = (int)(texH * scale);
    dst.x = box.x + (box.w - dst.w) / 2;
    dst.y = box.y + (box.h - dst.h);
    SDL_RenderCopy(renderer, tex, NULL, &dst);
}

static int GetSpriteDrawAlpha(const struct Sprite *spr)
{
    int alpha = 255;
    if (gPaletteFade.active)
    {
        alpha = (255 * (16 - gPaletteFade.y)) / 16;
        if (alpha < 0) alpha = 0;
    }

    if (spr != NULL && spr->oam.objMode == ST_OAM_OBJ_BLEND)
    {
        int eva = REG_BLDALPHA & 0x1F;
        if (eva > 16) eva = 16;
        alpha = (alpha * eva) / 16;
    }
    return alpha;
}

static void DrawCenteredAtGbaPos(SDL_Renderer *renderer, const SDL_Rect *vp,
                                 SDL_Texture *tex, int texW, int texH,
                                 int gbaCenterX, int gbaCenterY, int boxGbaSize,
                                 const struct Sprite *spr, int clipBottomGba)
{
    if (!tex || texW <= 0 || texH <= 0) return;

    int alpha = GetSpriteDrawAlpha(spr);

    u16 dispcnt = REG_DISPCNT;
    if ((dispcnt & DISPCNT_OBJWIN_ON) == 0 && (dispcnt & (DISPCNT_WIN0_ON | DISPCNT_WIN1_ON)))
    {
        u16 winout = REG_WINOUT;
        if ((winout & (1 << 4)) == 0)
        {
            bool inWindow = false;
            if (dispcnt & DISPCNT_WIN0_ON)
            {
                int x1 = (REG_WIN0H >> 8) & 0xFF, x2 = REG_WIN0H & 0xFF;
                int y1 = (REG_WIN0V >> 8) & 0xFF, y2 = REG_WIN0V & 0xFF;
                if (gbaCenterX >= x1 && gbaCenterX <= x2 && gbaCenterY >= y1 && gbaCenterY <= y2)
                    inWindow = true;
            }
            if (!inWindow && (dispcnt & DISPCNT_WIN1_ON))
            {
                int x1 = (REG_WIN1H >> 8) & 0xFF, x2 = REG_WIN1H & 0xFF;
                int y1 = (REG_WIN1V >> 8) & 0xFF, y2 = REG_WIN1V & 0xFF;
                if (gbaCenterX >= x1 && gbaCenterX <= x2 && gbaCenterY >= y1 && gbaCenterY <= y2)
                    inWindow = true;
            }
            if (!inWindow)
                return;
        }
    }

    if (alpha <= 0) return;

    float sx = (float)vp->w / 240.0f;
    float sy = (float)vp->h / 160.0f;

    int boxW = (int)(boxGbaSize * sx);
    int boxH = (int)(boxGbaSize * sy);
    int centerX = vp->x + (int)(gbaCenterX * sx);
    int bottomY = vp->y + (int)((gbaCenterY + 32) * sy);

    SDL_Rect box = { centerX - boxW / 2, bottomY - boxH, boxW, boxH };

    SDL_Rect oldClip;
    bool8 oldClipEnabled = SDL_RenderIsClipEnabled(renderer);
    SDL_RenderGetClipRect(renderer, &oldClip);

    SDL_Rect drawClip = oldClip;
    bool8 drawClipEnabled = oldClipEnabled;
    if (clipBottomGba > 0)
    {
        SDL_Rect limit;
        int bottomScreen = vp->y + (int)(clipBottomGba * sy);
        limit.x = vp->x;
        limit.y = vp->y;
        limit.w = vp->w;
        limit.h = bottomScreen - vp->y;
        if (limit.h < 0) limit.h = 0;

        if (drawClipEnabled)
        {
            SDL_Rect intersect;
            if (SDL_IntersectRect(&drawClip, &limit, &intersect))
                drawClip = intersect;
            else
                drawClip.w = drawClip.h = 0;
        }
        else
        {
            drawClip = limit;
            drawClipEnabled = TRUE;
        }
    }
    SDL_RenderSetClipRect(renderer, drawClipEnabled ? &drawClip : NULL);

    bool8 applyBg1 = sBg1EffectReady && sBg1EffectTex && IsMonMaskedBg1EffectActive();
    if (applyBg1 && EnsureHdCompositeRT(renderer, box.w, box.h))
    {
        SDL_Texture *prevTarget = SDL_GetRenderTarget(renderer);
        SDL_Rect rtViewport = { 0, 0, box.w, box.h };

        // The offscreen target uses its own coordinates; drop the screen clip.
        SDL_RenderSetClipRect(renderer, NULL);
        SDL_SetRenderTarget(renderer, sHdCompositeRT);
        SDL_RenderSetViewport(renderer, &rtViewport);
        SDL_SetRenderDrawColor(renderer, 0, 0, 0, 0);
        SDL_RenderClear(renderer);

        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureAlphaMod(tex, (Uint8)alpha);
        SDL_Rect hdBox = { 0, 0, box.w, box.h };
        DrawTextureBottomCenterFitBox(renderer, tex, texW, texH, hdBox);

        // Overlay real BG1 (stat arrows / mon-mask FX) clipped to HD alpha
        int eva = REG_BLDALPHA & 0x1F;
        if (eva > 16) eva = 16;
        int fxAlpha = (eva * 255) / 16;
        if (fxAlpha > 0)
        {
            SDL_BlendMode maskAdd = SDL_ComposeCustomBlendMode(
                SDL_BLENDFACTOR_DST_ALPHA, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD,
                SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
            SDL_SetTextureBlendMode(sBg1EffectTex, maskAdd);
            SDL_SetTextureAlphaMod(sBg1EffectTex, (Uint8)fxAlpha);

            int gbaBoxX = gbaCenterX - boxGbaSize / 2;
            int gbaBoxY = (gbaCenterY + 32) - boxGbaSize;
            SDL_Rect bg1Src = { gbaBoxX, gbaBoxY, boxGbaSize, boxGbaSize };
            if (bg1Src.x < 0) { bg1Src.w += bg1Src.x; bg1Src.x = 0; }
            if (bg1Src.y < 0) { bg1Src.h += bg1Src.y; bg1Src.y = 0; }
            if (bg1Src.x + bg1Src.w > DISPLAY_WIDTH) bg1Src.w = DISPLAY_WIDTH - bg1Src.x;
            if (bg1Src.y + bg1Src.h > DISPLAY_HEIGHT) bg1Src.h = DISPLAY_HEIGHT - bg1Src.y;
            if (bg1Src.w > 0 && bg1Src.h > 0)
            {
                // Map clipped GBA src into the same box space the HD sprite uses
                SDL_Rect bg1Dst = {
                    (int)((bg1Src.x - (gbaCenterX - boxGbaSize / 2)) * sx),
                    (int)((bg1Src.y - ((gbaCenterY + 32) - boxGbaSize)) * sy),
                    (int)(bg1Src.w * sx),
                    (int)(bg1Src.h * sy)
                };
                SDL_RenderCopy(renderer, sBg1EffectTex, &bg1Src, &bg1Dst);
            }
            SDL_SetTextureAlphaMod(sBg1EffectTex, 255);
            SDL_SetTextureBlendMode(sBg1EffectTex, SDL_BLENDMODE_BLEND);
        }

        SDL_RenderSetViewport(renderer, NULL);
        SDL_SetRenderTarget(renderer, prevTarget);

        SDL_RenderSetClipRect(renderer, drawClipEnabled ? &drawClip : NULL);
        SDL_Rect rtSrc = { 0, 0, box.w, box.h };
        SDL_RenderCopy(renderer, sHdCompositeRT, &rtSrc, &box);
        SDL_RenderSetClipRect(renderer, oldClipEnabled ? &oldClip : NULL);
        return;
    }

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(tex, (Uint8)alpha);
    DrawTextureBottomCenterFitBox(renderer, tex, texW, texH, box);
    SDL_RenderSetClipRect(renderer, oldClipEnabled ? &oldClip : NULL);
}

// Carousel / size-screen sprites use an OAM affine matrix around the sprite
// center. Reproduce that scale in SDL so the HD art follows the vanilla motion.
static void DrawCenteredScaledAtGbaPos(SDL_Renderer *renderer, const SDL_Rect *vp,
                                       SDL_Texture *tex, int texW, int texH,
                                       int gbaCenterX, int gbaCenterY,
                                       float scaleX, float scaleY,
                                       int boxGbaSize, const struct Sprite *spr)
{
    if (!tex || texW <= 0 || texH <= 0) return;

    int alpha = GetSpriteDrawAlpha(spr);
    if (alpha <= 0) return;

    float sx = (float)vp->w / 240.0f;
    float sy = (float)vp->h / 160.0f;

    int w = (int)(boxGbaSize * scaleX * sx);
    int h = (int)(boxGbaSize * scaleY * sy);
    if (w < 1) w = 1;
    if (h < 1) h = 1;

    int centerX = vp->x + (int)(gbaCenterX * sx);
    int centerY = vp->y + (int)(gbaCenterY * sy);
    SDL_Rect dst = { centerX - w / 2, centerY - h / 2, w, h };

    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureAlphaMod(tex, (Uint8)alpha);
    SDL_RenderCopy(renderer, tex, NULL, &dst);
}

static void RenderUiSlots(SDL_Renderer *renderer, const SDL_Rect *vp)
{
    for (int i = UI_SLOT_BASE; i < TOTAL_SPRITE_SLOTS; i++)
    {
        struct MonSpriteSlot *slot = &sSlots[i];
        if (!slot->active || slot->texture == NULL || !slot->uiWasVisible)
            continue;
        if (slot->uiSpriteId >= MAX_SPRITES)
            continue;

        struct Sprite *spr = &gSprites[slot->uiSpriteId];
        if (!spr->inUse)
            continue;

        if (slot->uiAffine)
            DrawCenteredScaledAtGbaPos(renderer, vp, slot->texture,
                                       slot->texW, slot->texH,
                                       slot->uiDrawX, slot->uiDrawY,
                                       slot->uiScaleX, slot->uiScaleY, 64, spr);
        else
            DrawCenteredAtGbaPos(renderer, vp, slot->texture,
                                 slot->texW, slot->texH,
                                 slot->uiDrawX, slot->uiDrawY, 64, spr, 0);
    }
}

void E621Mod_RenderActiveSprites(SDL_Renderer *renderer, const SDL_Rect *vp)
{
    if (!renderer || !vp) return;
    sFrameCounter++;
    bool8 remaskEffect = IsMonMaskedBg1EffectActive();

    if (gMain.inBattle)
    {
        (sSlots + 3)->active = FALSE;

        // Slot 0: Enemy Front Sprite
        u8 enemySprId = gBattlerSpriteIds[B_POSITION_OPPONENT_LEFT];
        if ((sSlots + 0)->active && (sSlots + 0)->texture != NULL && enemySprId < MAX_SPRITES)
        {
            struct Sprite *spr = &gSprites[enemySprId];
            if (spr->inUse && !spr->invisible)
            {
                if (remaskEffect)
                    SuppressMonMaskWindowsForBattler(spr, enemySprId);
                else
                    HideBattleSpriteViaObjWindow(spr);
                DrawCenteredAtGbaPos(renderer, vp, (sSlots + 0)->texture,
                                     (sSlots + 0)->texW, (sSlots + 0)->texH,
                                     spr->x + spr->x2, spr->y + spr->y2, 84, spr,
                                     GetBattleSafeBottomGba());
            }
        }

        // Slot 1: Player Back Sprite
        u8 playerSprId = gBattlerSpriteIds[B_POSITION_PLAYER_LEFT];
        if ((sSlots + 1)->active && (sSlots + 1)->texture != NULL && playerSprId < MAX_SPRITES)
        {
            struct Sprite *spr = &gSprites[playerSprId];
            if (spr->inUse && !spr->invisible)
            {
                if (remaskEffect)
                    SuppressMonMaskWindowsForBattler(spr, playerSprId);
                else
                    HideBattleSpriteViaObjWindow(spr);
                DrawCenteredAtGbaPos(renderer, vp, (sSlots + 1)->texture,
                                     (sSlots + 1)->texW, (sSlots + 1)->texH,
                                     spr->x + spr->x2, spr->y + spr->y2, 84, spr, 0);
            }
        }
    }
    else
    {
        (sSlots + 0)->active = FALSE;
        (sSlots + 1)->active = FALSE;

        // Slot 3: Intro / Summary Screen / Egg Hatch / UI Preview
        if ((sSlots + 3)->active && (sSlots + 3)->texture != NULL)
        {
            s16 monX, monY;
            const struct Sprite *uiSpr = NULL;
            if (E621Mod_GetActiveMonUiPos((sSlots + 3)->species, &monX, &monY, &uiSpr) && uiSpr != NULL)
            {
                u8 uiSprId = (u8)(uiSpr - gSprites);
                struct Sprite *spr = &gSprites[uiSprId];
                bool8 isSummaryScreen = (spr->oam.priority == 0 && spr->x == 40);
                if (isSummaryScreen || IsVanillaSpriteVisible(spr, FALSE))
                {
                    if (isSummaryScreen)
                        spr->invisible = TRUE;
                    else
                        HideVanillaGbaSpriteNonDestructive(spr);

                    DrawCenteredAtGbaPos(renderer, vp, (sSlots + 3)->texture,
                                         (sSlots + 3)->texW, (sSlots + 3)->texH,
                                         monX, monY, 80, spr, 0);
                }
            }
        }

        RenderUiSlots(renderer, vp);
    }
}



void E621Mod_ClearUiSprite(void)
{
    E621Mod_SetUiSpriteId(0xFFFF);
    sSlots[3].active = FALSE;
}


// ---------------------------------------------------------------------------
// Module Lifecycle & Main-Thread Texture Upload
// ---------------------------------------------------------------------------
void E621Mod_Init(SDL_Renderer *renderer)
{
    sRenderer = renderer;
    curl_global_init(CURL_GLOBAL_ALL);
    IMG_Init(IMG_INIT_PNG | IMG_INIT_JPG | IMG_INIT_WEBP);
    sCurlMutex = SDL_CreateMutex();
    sBgMutex = SDL_CreateMutex();
    sSpriteMutex = SDL_CreateMutex();
    for (int i = 0; i < TOTAL_SPRITE_SLOTS; i++)
        sSlots[i].uiSpriteId = 0xFFFF;
    LoadOrCreateConfig();
    E621Mod_RefreshBackgrounds();
}

void E621Mod_Update(void)
{
    if (!sRenderer) return;

    // 1. Upload any newly downloaded background wallpapers (no cutout)
    SDL_LockMutex(sBgMutex);
    for (int i = 0; i < E621_MAX_BG_COUNT; i++)
    {
        if (sPendingBgReady[i])
        {
            SDL_Texture *tex = CreateTextureFromMem(sRenderer, &sPendingBgBuffers[i], false);
            free(sPendingBgBuffers[i].data);
            sPendingBgBuffers[i].data = NULL;
            sPendingBgBuffers[i].size = 0;
            sPendingBgReady[i] = false;
            if (tex)
            {
                printf("[e621] Uploaded BG texture %d!\n", i);
                if (sBgTextures[i]) SDL_DestroyTexture(sBgTextures[i]);
                sBgTextures[i] = tex;
                if (i + 1 > sBgLoadedCount) sBgLoadedCount = i + 1;
            }
        }
    }
    SDL_UnlockMutex(sBgMutex);

    // 2. Upload any newly downloaded Pokémon sprites (with top-left cutout + memory cache)
    SDL_LockMutex(sSpriteMutex);
    for (int i = 0; i < TOTAL_SPRITE_SLOTS; i++)
    {
        if (sSlots[i].pendingReady)
        {
            SDL_Texture *tex = CreateTextureFromMem(sRenderer, &sSlots[i].pendingImg, true);
            free(sSlots[i].pendingImg.data);
            sSlots[i].pendingImg.data = NULL;
            sSlots[i].pendingImg.size = 0;
            sSlots[i].pendingReady = FALSE;
            if (tex)
            {
                int w = 0, h = 0;
                SDL_QueryTexture(tex, NULL, NULL, &w, &h);
                StoreInMemCache(sSlots[i].species, sSlots[i].seed, tex, w, h);
                sSlots[i].texture = tex;
                sSlots[i].texW = w;
                sSlots[i].texH = h;
            }
        }
    }
    SDL_UnlockMutex(sSpriteMutex);
}

void E621Mod_Shutdown(void)
{
    for (int i = 0; i < E621_MAX_BG_COUNT; i++)
        if (sBgTextures[i]) SDL_DestroyTexture(sBgTextures[i]);
    for (int i = 0; i < MAX_MEM_CACHE; i++)
        if (sTexCache[i].texture) SDL_DestroyTexture(sTexCache[i].texture);
    if (sFrameAtlas) SDL_DestroyTexture(sFrameAtlas);
    if (sBg1EffectTex) SDL_DestroyTexture(sBg1EffectTex);
    if (sHdCompositeRT) SDL_DestroyTexture(sHdCompositeRT);
    sBg1EffectTex = NULL;
    sHdCompositeRT = NULL;
    sBg1EffectReady = FALSE;
    if (sCurlMutex) SDL_DestroyMutex(sCurlMutex);
    if (sBgMutex) SDL_DestroyMutex(sBgMutex);
    if (sSpriteMutex) SDL_DestroyMutex(sSpriteMutex);
    if (sSharedCurl) curl_easy_cleanup(sSharedCurl);
    curl_global_cleanup();
}
