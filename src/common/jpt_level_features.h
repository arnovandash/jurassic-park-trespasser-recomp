/* What custom levels can ask for beyond the 1998 game, and what of it this runtime does. A level is playable when everything it
 * requires is supported; no package and no level is ever told by its name. */
#ifndef JPT_LEVEL_FEATURES_H
#define JPT_LEVEL_FEATURES_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    JPT_FEATURE_FULLY_SUPPORTED,
    JPT_FEATURE_PARTIALLY_SUPPORTED,
    JPT_FEATURE_NOT_SUPPORTED,
    JPT_FEATURE_NOT_REQUIRED, /* no level's flow or play needs it here */
    JPT_FEATURE_UNKNOWN
} jpt_feature_status_t;

typedef struct {
    const char* name; /* "ATX_ACTION_106" */
    const char* title;
    jpt_feature_status_t status;
    const char* evidence; /* where it takes effect */
    const char* note;
} jpt_level_feature_t;

/* EnableAiActivityEx: a bit is the activity's index in the brain's table, as Trespasser CE reads the 64-bit value. */
#define JPT_AI_ACT_BIT(index) (1ull << (index))
#define JPT_AI_ACT_SHOULDER_CHARGE JPT_AI_ACT_BIT(6)
#define JPT_AI_ACT_OUCH JPT_AI_ACT_BIT(8)
#define JPT_AI_ACT_HELP JPT_AI_ACT_BIT(9)
#define JPT_AI_ACT_HOWL JPT_AI_ACT_BIT(10)
#define JPT_AI_ACT_DIE JPT_AI_ACT_BIT(13)
#define JPT_AI_ACT_JUMP JPT_AI_ACT_BIT(15)
#define JPT_AI_ACT_MOVE_AWAY JPT_AI_ACT_BIT(16)
#define JPT_AI_ACT_DONT_TOUCH JPT_AI_ACT_BIT(17)
#define JPT_AI_ACT_STALK JPT_AI_ACT_BIT(19)
#define JPT_AI_ACT_CIRCLE JPT_AI_ACT_BIT(20)
#define JPT_AI_ACT_DASH JPT_AI_ACT_BIT(28)
#define JPT_AI_ACT_LOOK_AT JPT_AI_ACT_BIT(30)
#define JPT_AI_ACT_TASTE JPT_AI_ACT_BIT(31)
#define JPT_AI_ACT_BACK_AWAY JPT_AI_ACT_BIT(35)
/* Every bit Trespasser CE acts on; it ignores the others. */
#define JPT_AI_ACT_CE                                                                                                          \
    (JPT_AI_ACT_SHOULDER_CHARGE | JPT_AI_ACT_OUCH | JPT_AI_ACT_HELP | JPT_AI_ACT_HOWL | JPT_AI_ACT_DIE | JPT_AI_ACT_JUMP |     \
     JPT_AI_ACT_MOVE_AWAY | JPT_AI_ACT_DONT_TOUCH | JPT_AI_ACT_STALK | JPT_AI_ACT_CIRCLE | JPT_AI_ACT_DASH | JPT_AI_ACT_LOOK_AT | \
     JPT_AI_ACT_TASTE | JPT_AI_ACT_BACK_AWAY)
/* EnableWoodSapParticles: Trespasser CE reads these two bits of the value and no other. */
enum { JPT_WOOD_PARTICLES = 1u, JPT_SAP_PARTICLES = 2u, JPT_WOOD_SAP_PARTICLES = JPT_WOOD_PARTICLES | JPT_SAP_PARTICLES };

const jpt_level_feature_t* jpt_level_feature_at(int index); /* NULL past the last one */
const jpt_level_feature_t* jpt_level_feature(const char* name);
const char* jpt_feature_status_name(jpt_feature_status_t status);
/* A level that requires it may be played. */
int jpt_level_feature_playable(const char* name);

/* The feature an ActionType past the game's own is; NULL for one that neither ATX nor Trespasser CE gives an effect, which does
 * nothing in any of them. */
const jpt_level_feature_t* jpt_level_action_feature(int type);

#ifdef __cplusplus
}
#endif

#endif
