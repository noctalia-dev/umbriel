#ifndef UMBRIELFX_TYPES_SCENE_GUARD_H
#define UMBRIELFX_TYPES_SCENE_GUARD_H

/**
 * Check that every scene helper resolves into umbrielfx rather than libwlroots.
 *
 * umbrielfx's scene structs carry trailing fields wlroots knows nothing about,
 * so a node allocated by wlroots is short and umbrielfx reads those fields past
 * the end of it. Call this before building a scene: it returns NULL when the
 * helpers are sound, otherwise a message naming the first one that came from
 * elsewhere. The message points at a static buffer and stays valid.
 */
const char* umbrielfx_scene_check_helpers(void);

#endif
