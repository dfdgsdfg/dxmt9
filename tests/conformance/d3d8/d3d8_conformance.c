/*
 * Focused 32-bit x86 PE D3D8 conformance harness driver.
 *
 * Mirrors the RUN/PASS/FAIL/SKIP and start=N end=M chunk protocol used by
 * tests/conformance/d3d9/d3d9_conformance.c.
 */

#include "d3d8_conformance_fixtures.h"

const char* current_test8;
unsigned int checks_run8;
unsigned int checks_failed8;
unsigned int tests_skipped8;

static const struct test_case8 tests8[] = {
    {"exports_and_sdk_version", test_d3d8_exports_and_sdk_version},
    {"adapter_modes_and_identifier", test_d3d8_adapter_modes_and_identifier},
    {"caps_clamping_and_multisample", test_d3d8_caps_clamping_and_multisample},
    {"present_params_and_swapchain", test_d3d8_present_params_and_swapchain},
    {"vertex_shader_decl_and_handles", test_d3d8_vertex_shader_decl_and_handles},
    {"pixel_shader_handles_and_constants", test_d3d8_pixel_shader_handles_and_constants},
    {"tss_sampler_and_render_states", test_d3d8_tss_sampler_and_render_states},
    {"stateblock_tokens_and_shadows", test_d3d8_stateblock_tokens_and_shadows},
    {"rt_ds_null_preservation_and_wrapper_identity",
     test_d3d8_rt_ds_null_preservation_and_wrapper_identity},
    {"image_surface_desc_and_copyrects", test_d3d8_image_surface_desc_and_copyrects},
    {"indexed_base_vertex_and_visual_clear_draw",
     test_d3d8_indexed_base_vertex_and_visual_clear_draw},
    {"volume_and_cube_textures", test_d3d8_volume_and_cube_textures},
    {"copyrects_subrects_and_offsets", test_d3d8_copyrects_subrects_and_offsets},
    {"additional_swapchain_visual_and_reset_recovery",
     test_d3d8_additional_swapchain_visual_and_reset_recovery},
    {"mixed_vp_swvp_toggle_and_reset", test_d3d8_mixed_vp_swvp_toggle_and_reset},
    {"draw_up_and_multistream_d3dvsd_visual", test_d3d8_draw_up_and_multistream_d3dvsd_visual},
    {"clip_planes_and_stencil_visual", test_d3d8_clip_planes_and_stencil_visual},
    {"ps1x_legacy_tex_ops_visual", test_d3d8_ps1x_legacy_tex_ops_visual},
    {"vs11_d3dvsd_const_and_skip_visual", test_d3d8_vs11_d3dvsd_const_and_skip_visual},
    {"r8g8b8_format_contract", test_d3d8_r8g8b8_format_contract},
};

static bool load_d3d8_api(struct d3d8_api* api) {
  memset(api, 0, sizeof(*api));
  api->module = LoadLibraryA("d3d8.dll");
  if (!api->module) {
    printf("FAIL load: LoadLibraryA(\"d3d8.dll\") failed (err=%lu)\n",
           (unsigned long)GetLastError());
    return false;
  }
  api->create8 = (PFN_Direct3DCreate8)(void*)GetProcAddress(api->module, "Direct3DCreate8");
  api->validate_ps =
      (PFN_ValidatePixelShader)(void*)GetProcAddress(api->module, "ValidatePixelShader");
  api->validate_vs =
      (PFN_ValidateVertexShader)(void*)GetProcAddress(api->module, "ValidateVertexShader");
  api->debug_set_mute = (PFN_DebugSetMute)(void*)GetProcAddress(api->module, "DebugSetMute");
  api->get_sw_info = (PFN_D3D8GetSWInfo)(void*)GetProcAddress(api->module, "D3D8GetSWInfo");
  if (!api->create8) {
    printf("FAIL load: missing Direct3DCreate8 export\n");
    return false;
  }
  return true;
}

int main(int argc, char** argv) {
  size_t total = ARRAY_SIZE(tests8);
  size_t start = 0;
  size_t end = total;

  setvbuf(stdout, NULL, _IONBF, 0);

  for (int i = 1; i < argc; ++i) {
    if (strcmp(argv[i], "--list") == 0) {
      for (size_t idx = 0; idx < total; ++idx) {
        printf("%u:%s\n", (unsigned int)idx, tests8[idx].name);
      }
      return 0;
    }
    if (strncmp(argv[i], "start=", 6) == 0) {
      start = (size_t)strtoul(argv[i] + 6, NULL, 10);
    } else if (strncmp(argv[i], "end=", 4) == 0) {
      end = (size_t)strtoul(argv[i] + 4, NULL, 10);
    }
  }
  if (end > total) end = total;
  if (start > end) start = end;

  struct d3d8_api api;
  if (!load_d3d8_api(&api)) return 1;

  unsigned int failed_tests = 0;
  for (size_t idx = start; idx < end; ++idx) {
    unsigned int prev_failed = checks_failed8;
    unsigned int prev_skipped = tests_skipped8;
    current_test8 = tests8[idx].name;
    printf("RUN [%u:%s]\n", (unsigned int)idx, current_test8);
    tests8[idx].func(&api);
    if (checks_failed8 > prev_failed) {
      ++failed_tests;
      printf("FAIL [%s]\n", current_test8);
    } else if (tests_skipped8 > prev_skipped) {
      printf("SKIP [%s]\n", current_test8);
    } else {
      printf("PASS [%s]\n", current_test8);
    }
  }

  printf("SUMMARY tests=%u checks=%u failed_checks=%u failed_tests=%u skipped=%u\n",
         (unsigned int)(end - start), checks_run8, checks_failed8, failed_tests, tests_skipped8);
  return (failed_tests == 0) ? 0 : 1;
}
