/**
 * @file test_fxpreset.c
 * @brief Reading a ReShade-style preset: techniques in run order, uniform values per effect file, comments.
 */
#include "runner.h"

#include <relift/fxpreset.h>

static const char *g_text =
    "# a preset\n"
    "PreprocessorDefinitions=\n"
    "Techniques=Clarity@Clarity.fx, SMAA@SMAA.fx,Tonemap@Tonemap.fx\n"
    "TechniqueSorting=Tonemap@Tonemap.fx,Clarity@Clarity.fx\n"
    "\n"
    "[Clarity.fx]\n"
    "ClarityStrength=0.400000\n"
    "ClarityBlendMode = 2\n"
    "; comment\n"
    "[Tonemap.fx]\n"
    "Gamma=2.200000,2.200000,1.000000\n"
    "ClarityStrength=0.9\n";

TEST(fx_preset_lists_techniques_in_sorting_order_then_the_rest_as_listed)
{
    rl_fx_preset p;
    CHECK(rl_fx_preset_parse(g_text, &p));
    CHECK_EQ(p.ntechniques, 3u);
    CHECK(!strcmp(p.techniques[0].name, "Tonemap") && !strcmp(p.techniques[0].file, "Tonemap.fx"));
    CHECK(!strcmp(p.techniques[1].name, "Clarity"));
    CHECK(!strcmp(p.techniques[2].name, "SMAA") && !strcmp(p.techniques[2].file, "SMAA.fx"));
    rl_fx_preset_free(&p);
}

TEST(fx_preset_keeps_values_per_effect_file)
{
    rl_fx_preset p;
    CHECK(rl_fx_preset_parse(g_text, &p));
    CHECK(!strcmp(rl_fx_preset_get(&p, "Clarity.fx", "ClarityStrength"), "0.400000"));
    CHECK(!strcmp(rl_fx_preset_get(&p, "Tonemap.fx", "ClarityStrength"), "0.9"));
    CHECK(!strcmp(rl_fx_preset_get(&p, "Clarity.fx", "ClarityBlendMode"), "2"));
    CHECK(rl_fx_preset_get(&p, "Clarity.fx", "Gamma") == NULL);
    float v[4];
    CHECK_EQ(rl_fx_floats(rl_fx_preset_get(&p, "Tonemap.fx", "Gamma"), v, 4), 3u);
    CHECK(v[0] == 2.2f && v[2] == 1.0f);
    rl_fx_preset_free(&p);
    CHECK(rl_fx_preset_parse("", &p) && p.ntechniques == 0 && p.nvalues == 0);
}
