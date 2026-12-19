#!/usr/bin/env bash
set -euo pipefail

# FINAL FANTASY XIV: A Realm Reborn Official Benchmark (Character Creation)
# Square Enix Crystal Tools / Luminous-era D3D9 MMO benchmark.
# Launches game/ffxiv.exe directly with SYS.* arguments so the full multi-scene
# benchmark runs automatically without GUI launcher clicks.
#
# Env knobs:
#   DXMT9_FFXIV_ARR_PRESET  standard | high | maximum  (default high)
#   DXMT9_FFXIV_ARR_RES_X   width in px                (default 1280)
#   DXMT9_FFXIV_ARR_RES_Y   height in px               (default 720)

script_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
source "$script_dir/common.sh"

preset=${DXMT9_FFXIV_ARR_PRESET:-high}
res_x=${DXMT9_FFXIV_ARR_RES_X:-1280}
res_y=${DXMT9_FFXIV_ARR_RES_Y:-720}

if ! [[ "$res_x" =~ ^[1-9][0-9]*$ && "$res_y" =~ ^[1-9][0-9]*$ ]]; then
  echo "[ffxiv-arr] DXMT9_FFXIV_ARR_RES_X and DXMT9_FFXIV_ARR_RES_Y must be positive integers" >&2
  exit 2
fi

case "$preset" in
  standard)
    preset_args=(
      SYS.GeneralQuality=1
      SYS.OcclusionCulling=1
      SYS.LodType=1
      SYS.StreamingType=0
      SYS.ReflectionType=1
      SYS.AntiAliasing=0
      SYS.TranslucentQuality=0
      SYS.GrassQuality=1
      SYS.ShadowLOD=1
      SYS.ShadowVisibilityTypeSelf=1
      SYS.ShadowVisibilityTypeOther=1
      SYS.ShadowTextureSizeType=1
      SYS.ShadowCascadeCountType=1
      SYS.ShadowSoftShadowType=0
      SYS.PhysicsTypeSelf=1
      SYS.PhysicsTypeOther=1
      SYS.TextureFilterQuality=1
      SYS.TextureAnisotropicQuality=0
      SYS.Vignetting=0
      SYS.RadialBlur=1
      SYS.SSAO=0
      SYS.Glare=1
      SYS.DepthOfField=1
    )
    ;;
  high)
    preset_args=(
      SYS.GeneralQuality=2
      SYS.OcclusionCulling=0
      SYS.LodType=0
      SYS.StreamingType=0
      SYS.ReflectionType=2
      SYS.AntiAliasing=1
      SYS.TranslucentQuality=1
      SYS.GrassQuality=2
      SYS.ShadowLOD=0
      SYS.ShadowVisibilityTypeSelf=1
      SYS.ShadowVisibilityTypeOther=1
      SYS.ShadowTextureSizeType=2
      SYS.ShadowCascadeCountType=2
      SYS.ShadowSoftShadowType=1
      SYS.PhysicsTypeSelf=2
      SYS.PhysicsTypeOther=2
      SYS.TextureFilterQuality=2
      SYS.TextureAnisotropicQuality=1
      SYS.Vignetting=1
      SYS.RadialBlur=1
      SYS.SSAO=1
      SYS.Glare=2
      SYS.DepthOfField=1
    )
    ;;
  maximum)
    preset_args=(
      SYS.GeneralQuality=2
      SYS.OcclusionCulling=0
      SYS.LodType=0
      SYS.StreamingType=0
      SYS.ReflectionType=3
      SYS.AntiAliasing=1
      SYS.TranslucentQuality=1
      SYS.GrassQuality=3
      SYS.ShadowLOD=0
      SYS.ShadowVisibilityTypeSelf=1
      SYS.ShadowVisibilityTypeOther=1
      SYS.ShadowTextureSizeType=2
      SYS.ShadowCascadeCountType=2
      SYS.ShadowSoftShadowType=1
      SYS.PhysicsTypeSelf=2
      SYS.PhysicsTypeOther=2
      SYS.TextureFilterQuality=2
      SYS.TextureAnisotropicQuality=2
      SYS.Vignetting=1
      SYS.RadialBlur=1
      SYS.SSAO=2
      SYS.Glare=2
      SYS.DepthOfField=1
    )
    ;;
  *)
    echo "[ffxiv-arr] DXMT9_FFXIV_ARR_PRESET must be standard, high, or maximum" >&2
    exit 2
    ;;
esac

ffxiv_args=(
  SYS.Language=1
  SYS.Fps=0
  SYS.ScreenMode=0
  "SYS.ScreenWidth=${res_x}"
  "SYS.ScreenHeight=${res_y}"
  "SYS.FullScreenWidth=${res_x}"
  "SYS.FullScreenHeight=${res_y}"
  SYS.Gamma=50
  "${preset_args[@]}"
)

echo "[ffxiv-arr] preset=$preset resolution=${res_x}x${res_y}"
echo "[ffxiv-arr] args=${ffxiv_args[*]}"

exp_stage_dxmt9

# Default to VSync OFF so benchmark runs reflect uncapped throughput;
# callers can still opt back in with DXMT9_DISABLE_VSYNC=0.
export DXMT9_DISABLE_VSYNC="${DXMT9_DISABLE_VSYNC:-1}"

app_root="$exp_repo_root/experiments/apps_3rd/app-d3d9-ffxiv-arr-bench"
export DXMT9_EXPERIMENT_WORKDIR="$app_root/game"

exp_run_wine_binary "$DXMT9_EXPERIMENT_BINARY" "${ffxiv_args[@]}"
