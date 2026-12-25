# Metal shader sources (AIR)

The Metal renderer (`src/core/gpu_metal.c`) uses the shaders in
`data/shaders/deko3d/`, which take what varies from their uniform blocks, and
the ones here for what the deko3d renderer does not have: multisampling and
adaptive downsampling.

Nothing is compiled when the core runs, and there is no Metal source:
`tools/regen_metal_air.py` translates the GLSL to AIR, the Apple Intermediate
Representation, in Metal's library container, and writes it compressed to
`src/common/metal/embedded_air.inc`. The build only sees that file. Run the
script after editing a source here or there, and commit the two together:

    OPT=<opt of LLVM 3.5> python3 tools/regen_metal_air.py

`tools/metal_air.py` says where that `opt` comes from. With `--check` the
script only compares the sources with those the file was made of, which needs
no tools; the tests do that.
