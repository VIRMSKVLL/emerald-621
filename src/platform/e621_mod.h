#ifndef E621_MOD_H
#define E621_MOD_H

#include "global.h"

#define E621_MAX_BG_COUNT 32

struct SDL_Renderer;
struct SDL_Texture;
struct SDL_Rect;
struct Sprite;

// Lifecycle & Renderer Hooks (called from src/platform/sdl2.c)
void E621Mod_Init(struct SDL_Renderer *renderer);
void E621Mod_Shutdown(void);
void E621Mod_Update(void);

// Feature 1: e621 Random Background List
int E621Mod_GetBgCount(void);
struct SDL_Texture *E621Mod_GetBgTexture(int index);
void E621Mod_RefreshBackgrounds(void);

// Feature 2: Dynamic In-Game Window Frame Border
void E621Mod_RenderDynamicBorder(struct SDL_Renderer *renderer, const struct SDL_Rect *gameViewport);

// Feature 3: HD e621 Pokémon Battle/Summary/Party Sprites
void E621Mod_OnLoadMonPic(s32 species, bool8 isFrontPic);
void E621Mod_RerollActiveSprites(void);
void E621Mod_PreDrawFrame(void);
void E621Mod_RenderActiveSprites(struct SDL_Renderer *renderer, const struct SDL_Rect *gameViewport);
bool8 E621Mod_HasActiveSprites(void);
void E621Mod_SetUiSpriteId(u16 spriteId);
void E621Mod_ClearUiSprite(void);
void E621Mod_RegisterUiSprite(u16 spriteId, s32 species, bool8 isFront);
void E621Mod_UnregisterUiSprite(u16 spriteId);
void E621Mod_UnregisterAllUiSprites(void);
void E621Mod_OnTrainerSpriteDrawn(u8 battler);

// Stat-up/down (and other mon-masked BG1) effects: capture + re-apply onto HD alpha
bool8 E621Mod_NeedsBg1EffectCapture(void);
void E621Mod_SetBg1EffectPixels(const u32 *argb240x160); // NULL clears

bool8 E621Mod_GetActiveMonUiPos(s32 species, s16 *outX, s16 *outY, const struct Sprite **outSpr);
void E621Mod_HideActiveMonUiSprite(void);

#endif // E621_MOD_H
