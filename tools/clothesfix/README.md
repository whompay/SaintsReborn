# clothesfix

Makes `dist/core/ClothesFix/clothes.bin`: new bone weights for a few models whose
clothes or hair hang on the wrong part of the skeleton, so that legs walk out of
a skirt or a coat, a lock of hair shoots away with the arm, or the tie of a work
shirt sinks into the chest at a run. `core/ClothesFix/patch.lua` puts them into
the player's own copy of the models.

The file is worked out from the game's own models, so it is never stored in this
repository. Setup builds `clothesfix` with the game and runs it on the player's PC:

    clothesfix <dist\game\packfiles> dist\core\ClothesFix\clothes.bin

It takes a few long steps with each model's skeleton, looks for skin that comes
out through the cloth over it, and lets the cloth take over how the skin under it
moves. A model where that doesn't clearly help stays as it is. Only the four
weights and four bone numbers of a vertex change.
