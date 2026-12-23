"""This port's edits to seven of the iPad's shaders, applied while the player's own .ipa is extracted.

Colour grading (brightness, contrast, saturation of the settings menu) at the end of the world, model and water pixel
shaders, and in WorldPs.glsl the shadow map read the right way up, with a small bias. Only the lines this port adds are
here; the shaders themselves come from the player's copy. The SHA-256 of the original and of the result are checked,
so an unknown version stops with an error instead of a game with wrong shadows.
"""
import hashlib


def _grade(pivot="0.45", lift="0.46"):
    return ["\tgl_FragColor.xyz *= pc_color_grade.x;\n",
            "\tHIGHP float luma = dot(gl_FragColor.xyz, vec3(0.299, 0.587, 0.114));\n",
            "\tgl_FragColor.xyz = mix(vec3(luma, luma, luma), gl_FragColor.xyz, pc_color_grade.z);\n",
            "\tgl_FragColor.xyz = clamp(((gl_FragColor.xyz - %s) * pc_color_grade.y) + %s, 0.0, 1.0);\n" % (pivot, lift)]


# name: (SHA-256 of the original, of the result, [(first line replaced, line after the last, new lines)])
PATCHES = {
    "ModelXYZ_UV_RGBA_Ps.glsl": (
        "679eb03e4bbbf5dcb7991155fcf11b1974189ebb79e4c2211442ad565cc234c7",
        "a038cf4d43110bb5c30af5fe95a7308377b1f3107abbc182a7434a47bdd31bb6", [(33, 33, _grade())]),
    "ModelXYZ_UV_XYZ_IIII_BBBB_Ps.glsl": (
        "a67343b7e52a3f390f4c6b90e4f3de48c3371ba988ebef97645740d1331aec40",
        "9bebab912c448ad00d541db3a8dbc6b8d51097991105017ae16ccc2fe0f43688", [(42, 42, _grade())]),
    "ModelXYZ_UV_XYZ_Ps.glsl": (
        "17a1e4b45f2d9fe4055af2b9e3841251b6d891813433b397e22092c09848824c",
        "bf294e0cfc968a75d015f026bab5450598d80274bb97cc21ed162326961d9a71", [(73, 73, _grade())]),
    "WaterPs.glsl": (
        "6a7a42faae092d45baac3ce791e1aaafc77692a48d92b1ba6829b19783970355",
        "a513b349675be409dd37420ea9efd7f417f953ec0a040608f00929c6d04a2ea8", [(21, 21, _grade())]),
    "WaveyWaterPs.glsl": (
        "faeba5b19b2e6fe1ce3c32626d4848e7a874179bd0b4f340a4182593ec297ba8",
        "860326e0267ad812ba24a6e1fd0919bddf27f64514d5162c878e2e51726b4af3", [(25, 25, _grade())]),
    "WaveyWaterSimplePs.glsl": (
        "faeba5b19b2e6fe1ce3c32626d4848e7a874179bd0b4f340a4182593ec297ba8",
        "860326e0267ad812ba24a6e1fd0919bddf27f64514d5162c878e2e51726b4af3", [(25, 25, _grade())]),
    "WorldPs.glsl": (
        "c423a4658bd5549b083743601fbc7dca0fa27ff48b108aadc02f7d205b2a4bf3",
        "7dee4bb710a03fed0a4d3ccae0998cc44c6ab64855aa92fe024f18cb354449f9", [
            (33, 33, ["\tLOWP float shadowFactor = 1.0;\n"]),
            (40, 40, ["\tvec2 shadowSampleUV = vec2(shadowUVZ.x, 1.0 - shadowUVZ.y);\n",
                      "\tfloat shadowBias = 0.0018;\n"]),
            (53, 55, ["\t\tsdwMapDepth = TEX2D(tex_sampler1, vec2(shadowSampleUV.x + poissonDisk[i].x, "
                      "shadowSampleUV.y + poissonDisk[i].y)).x;\n",
                      "\t\tif(sdwMapDepth + shadowBias < shadowUVZ.z)\n"]),
            (67, 69, ["\tfloat sdwMapDepth = TEX2D(tex_sampler1, shadowSampleUV).x;\n",
                      "\tfloat shadowed = (sdwMapDepth + shadowBias < shadowUVZ.z) ? 1.0 : 0.0;\n"]),
            (80, 81, ["\tshadowFactor = mix(shadow, 1.0, fade);\n", "\tambient *= shadowFactor;\n"]),
            (114, 114, _grade("0.46", "0.47")),
        ]),
}


def patched(name, data):
    """The shader as the game needs it (bytes), or None when `data` isn't the version the edits were made for."""
    if name not in PATCHES:
        return data
    before, after, edits = PATCHES[name]
    digest = hashlib.sha256(data).hexdigest()
    if digest == after:
        return data
    if digest != before:
        return None
    lines = data.decode("utf-8").splitlines(keepends=True)
    for start, end, new in reversed(edits):
        lines[start:end] = new
    result = "".join(lines).encode("utf-8")
    return result if hashlib.sha256(result).hexdigest() == after else None
