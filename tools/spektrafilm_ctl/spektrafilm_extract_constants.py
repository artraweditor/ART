#!/usr/bin/env python3
#
# One-off helper for spektrafilm_mkctl.py: extract from the negs Rust sources
# (https://github.com/noahhaasis/negs) the spectral and colorimetric constants
# that are compiled into the negs binaries instead of being shipped in its
# data directory (CMFs, illuminant spectra, chromatic adaptation matrices,
# RGB colourspaces), and save them to spektrafilm_constants.json.
#
# usage: spektrafilm_extract_constants.py <negs-checkout> [output.json]

import json
import os
import re
import sys

import numpy

NUM = r'[-+]?(?:\d+\.\d*|\.\d+|\d+)(?:[eE][-+]?\d+)?'


def block_after(src, start):
    """the text of the bracketed block starting at the first '[' or '{'
    at or after start"""
    i = start
    while src[i] not in '[{':
        i += 1
    opening = src[i]
    closing = ']' if opening == '[' else '}'
    depth = 0
    for j in range(i, len(src)):
        if src[j] == opening:
            depth += 1
        elif src[j] == closing:
            depth -= 1
            if depth == 0:
                return src[i:j + 1]
    raise ValueError('unbalanced block')


def strip_comments(src):
    return re.sub(r'//[^\n]*', '', src)


def const_array(src, name):
    m = re.search(r'const\s+' + name + r'\s*:[^=]*=', src)
    if not m:
        raise KeyError(name)
    vals = [float(v) for v in re.findall(NUM, block_after(src, m.end()))]
    return vals


def matrix(src, name):
    v = const_array(src, name)
    assert len(v) == 9, (name, len(v))
    return [v[0:3], v[3:6], v[6:9]]


def colourspace(src, name):
    m = re.search(r'name:\s*"' + re.escape(name) + '"', src)
    start = src.rfind('RgbColourspace {', 0, m.start())
    body = block_after(src, start + len('RgbColourspace '))
    res = {}
    for key, n in [('whitepoint_xy', 2), ('whitepoint_xyz', 3),
                   ('rgb_to_xyz', 9), ('xyz_to_rgb', 9)]:
        k = re.search(r'\b' + key + r'\s*:', body)
        vals = [float(v) for v in re.findall(NUM, block_after(body, k.end()))]
        assert len(vals) == n, (name, key, len(vals))
        if n == 9:
            vals = [vals[0:3], vals[3:6], vals[6:9]]
        res[key] = vals
    return res


def read(root, rel):
    with open(os.path.join(root, rel)) as f:
        return strip_comments(f.read())


def main():
    root = sys.argv[1]
    out = sys.argv[2] if len(sys.argv) > 2 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), 'spektrafilm_constants.json')
    spectral = read(root, 'crates/spektrafilm-math/src/spectral.rs')
    enlarger = read(root, 'crates/spektrafilm-core/src/enlarger.rs')
    csdata = read(root, 'crates/spektrafilm-math/src/colorspace_data.rs')
    gamut = read(root, 'crates/spektrafilm-core/src/gamut_compression.rs')
    params = read(root, 'crates/spektrafilm-core/src/params.rs')

    def f32(v):
        # the knees are f32 in negs, widened to f64 where they are used
        return float(numpy.float32(v))

    def default_knee(name):
        m = re.search(r'fn ' + name + r'\(\)[^{]*\{', params)
        return [f32(v) for v in re.findall(NUM, block_after(params, m.end()))]

    def int_const(src, name):
        return int(re.search(r'const\s+' + name + r'\s*:\s*usize\s*=\s*(\d+)',
                             src).group(1))

    res = {
        'source': 'extracted from the negs sources '
        '(https://github.com/noahhaasis/negs, GPLv3) by '
        'spektrafilm_extract_constants.py',
        'wavelengths': list(range(380, 781, 5)),
        'cmf': {c: const_array(spectral, f'CMF_{c}_F64') for c in 'XYZ'},
        'illuminants': {
            'D50': const_array(spectral, 'ILLUMINANT_D50_F64'),
            'D55': const_array(spectral, 'ILLUMINANT_D55_F64'),
            'D65': const_array(spectral, 'ILLUMINANT_D65_F64'),
            'T': const_array(spectral, 'ILLUMINANT_T_F64'),
            'K75P': const_array(spectral, 'ILLUMINANT_K75P_F64'),
            'TH-KG3': const_array(enlarger, 'ILLUMINANT_TH_KG3_F64'),
        },
        # whites used by spectral::illuminant_xyz_f64 for the baked tables
        'illuminant_xyz': {
            k: const_array(spectral, f'{k}_ILLUMINANT_XYZ_F64')
            for k in ['D50', 'D55', 'D65', 'T', 'K75P']
        },
        'cat02': matrix(csdata, 'CAT02'),
        'cat02_inverse': matrix(csdata, 'CAT02_INVERSE'),
        'cat16': matrix(csdata, 'CAT16'),
        'cat16_inverse': matrix(csdata, 'CAT16_INVERSE'),
        'colourspaces': {
            n: colourspace(csdata, n)
            for n in ['sRGB', 'Display P3', 'ITU-R BT.2020']
        },
        # output gamut compression (gamut_compression.rs, oklch)
        'oklab': {
            'xyz_to_lms': matrix(gamut, 'M1_XYZ_TO_LMS'),
            'lms_to_xyz': matrix(gamut, 'M1_LMS_TO_XYZ'),
            'lms_to_lab': matrix(gamut, 'M2_LMS_TO_LAB'),
            'lab_to_lms': matrix(gamut, 'M2_LAB_TO_LMS'),
        },
        'gamut_compression': {
            'n_l': int_const(gamut, 'N_L'),
            'n_h': int_const(gamut, 'N_H'),
            'n_bisect': int_const(gamut, 'N_BISECT'),
            # Space::table_geometry for oklch: (l_min, l_max, chroma_upper)
            'geometry': [float(v) for v in re.findall(NUM, re.search(
                r'Space::Oklch \| Space::Oklrab\s*=>\s*\(([^)]*)\)',
                gamut[gamut.index('fn table_geometry'):]).group(1))],
            'knee': default_knee('default_output_gamut_knee'),
            'lightness': default_knee('default_gamut_lightness'),
        },
    }
    for k, v in list(res['cmf'].items()) + list(res['illuminants'].items()):
        assert len(v) == 81, (k, len(v))
    with open(out, 'w') as f:
        json.dump(res, f, indent=1)
    print(f'written {out}')


if __name__ == '__main__':
    main()
