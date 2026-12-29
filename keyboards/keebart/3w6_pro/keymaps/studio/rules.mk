VIA_ENABLE = yes
VIAL_ENABLE = yes
VIALRGB_ENABLE = yes
CAPS_WORD_ENABLE = yes
REPEAT_KEY_ENABLE = yes

# Studio routes mouse keys through linker wrappers. LTO can inline QMK's
# native repeat task while presses go to Studio, leaving held keys idle.
LTO_ENABLE = no

include keyboards/keebart/common/studio_rgb.mk
include keyboards/keebart/common/studio_test.mk
