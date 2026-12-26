# Direct3D shader sources

The HLSL sources of the shaders the Direct3D 11 and 12 renderers use. Both have
the same ones, as DXBC in `src/common/d3d_common/embedded_dxbc/`, which
`src/common/d3d_common/embedded_shaders.c` puts into tables and
`src/core/gpu_hw_d3d.c` chooses from.

The build does not run a shader compiler: the `.inc` files are in the
repository. `tools/regen_d3d_common_dxbc.py` is for whoever edits a `.hlsl`
file here:

    python3 tools/regen_d3d_common_dxbc.py

It runs `fxc.exe` (Shader Model 5.0, `/O3`, `/E main`) on each file and writes
the `.inc` files. Commit both together.

### Microsoft `fxc.exe` is required

The regen script will refuse to write `.inc` files produced by any compiler
other than Microsoft's `fxc.exe`. The check parses the DXBC `RDEF` chunk and
matches the creator string against a Microsoft-prefix allowlist.

The reason is empirical: Wine ships its own `d3dcompiler_47.dll`
implementation (vkd3d-shader), and that compiler's output, while a valid
DXBC container, doesn't pass the Microsoft D3D12 runtime's
`CreateGraphicsPipelineState` validation for non-trivial shaders. The
failure mode is `E_FAIL` (0x80004005) at PSO-creation time with no
useful diagnostic from `Log_ErrorPrintf`. Commit cd971cd shipped a
vkd3d-shader-compiled `vram_copy_ps.inc` and broke the entire D3D12
backend on launch; da20f5b reverts it. The script's creator-string
validator exists to prevent that mistake from recurring.

### Installing Microsoft `fxc.exe`

**Windows**: Install the Windows 10 or 11 SDK from Microsoft. `fxc.exe`
ends up at
`C:\Program Files (x86)\Windows Kits\10\bin\<version>\x64\fxc.exe` (or
the same path under `\Program Files\` if the 64-bit SDK is installed).
The regen script auto-detects it there.

**Linux**: Microsoft's `fxc.exe` is a Windows x86 PE binary and runs
fine under Wine - the trick is just to get the SDK installed inside a
Wine prefix. Two options:

* Run the Windows SDK installer (`winsdksetup.exe` from Microsoft) under
  `wine` and select the Windows SDK Signing Tools / SDK component that
  ships `fxc.exe`. The default install puts it at
  `<prefix>/drive_c/Program Files (x86)/Windows Kits/10/bin/<version>/x64/fxc.exe`,
  which the regen script picks up automatically.
* Or extract `fxc.exe` + `d3dcompiler_47.dll` directly from the SDK MSI
  using `msiextract` from `msitools`, drop both in any directory, and
  pass `--fxc PATH/TO/fxc.exe` to the regen script. Both files must
  live in the same directory so Wine's loader finds Microsoft's
  `d3dcompiler_47.dll` before falling back to its bundled
  vkd3d-shader version.

The script searches for `fxc.exe` in: `$WINEPREFIX` (if set), `~/.wine`,
and any subdirectory under `~/.local/share/wineprefixes/` that has a
`drive_c` tree. Set `WINEPREFIX` to your prefix path if it lives
elsewhere.

The `--wine PATH` flag lets you point at a specific wine binary if
`wine` isn't on `$PATH`.

## Filename convention

Stage is encoded in the suffix:

* `.vs.hlsl` -> vertex shader  (compiled as `vs_5_0`)
* `.ps.hlsl` -> pixel shader   (compiled as `ps_5_0`)
* `.cs.hlsl` -> compute shader (compiled as `cs_5_0`)
* `.gs.hlsl` -> geometry shader (compiled as `gs_5_0`)

`D3D_FEATURE_LEVEL_11_0`, which these are for, has Shader Model 5.0.

## Template variants

A shader with several variants, one for each combination of `/D` defines, has
them listed in `TEMPLATE_VARIANTS` in `tools/regen_d3d_common_dxbc.py`. A new one
also needs its place in the tables of `embedded_shaders.c`.
