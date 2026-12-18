# spektrafilm.ctl: generator and tests

`spektrafilm.ctl` ports the per-pixel core of the
[spektrafilm](https://github.com/andreavolpato/spektrafilm) film simulation to
CTL, following its Rust port in [negs](https://github.com/noahhaasis/negs):

1. **Expose:** spectral upsampling of the linear Rec.2020 input, using a
   reflectance LUT (`athanor2026beta2`), to the film's raw exposure.
2. **Develop the film:** characteristic curves, plus the non-spatial part of
   the DIR couplers.
3. **Print:** a spectral enlarger with dichroic filters and neutral print
   filters, onto the paper's spectral sensitivity, with print exposure
   compensation and preflash.
4. **Develop the print.**
5. **Scan:** under the paper's viewing illuminant, then CAT02 to Rec.2020.
6. **Optional auto Y/M shifts:** neutralize mid-grey.

The script does not simulate grain, halation, diffusion, blur, the spatial
diffusion of the DIR couplers or glare.

## Approximations

ART bakes the script into a 3D LUT (36³ by default) every time a parameter
changes, so the script trades a little accuracy for speed:

- **Spectral sums.** The print (film density to paper exposure) and the scan
  (density to XYZ) are sums over 81 wavelengths of 10^-(d · cd(λ)) times a
  light. Each is replaced by `--terms` (default 12) exponential terms
  10^-(d · X_k) λ_k, with nodes X and weights λ fitted by the generator over
  the density range of the stock: Levenberg-Marquardt on the nodes, starting
  from groups of wavelengths with similar dye densities, and linear least
  squares for the weights, minimizing the relative error.
  - The scan light (the viewing illuminant) is fixed, so each stock has one
    set of weights.
  - The print light depends on the C, M, Y filters, but each dichroic filter
    transmits t + (1 - t) D(λ), with t = 10^(-cc / 100): the filtered lamp is
    exactly a combination of 8 fixed spectra, with coefficients that depend
    only on the filter values. Each film and paper pair has weights for each
    of the 8 spectra, which the script combines once per call. So the
    approximation holds for any filter, exposure or gamma setting. The
    preflash is the print sum at zero film density.
- **tc tables.** The film raw exposure as a function of the tc chromaticity
  is a 96² table per film (negs uses a 192² table with Mitchell bicubic
  filtering), interpolated with Catmull-Rom bicubic filtering.

Compared with the exact pipeline (the numpy model, which matches negs), the
differences are well below the error of the 3D LUT ART bakes the exact
pipeline into, which is about ΔE00 0.2 on average, with a 99th percentile of
about 3. Over all the films and papers, with four parameter sets, on a 17³
lattice of the LUT, the difference is ΔE00 0.014 on average, with a 99th
percentile of 0.1 and a maximum of 1.1 (the `approx` test). The smaller tc
table gives most of the maximum; the spectral sums alone (12 terms) give
0.01 on average and at most 0.2. A 36³ bake takes about 0.17 s (0.4 s with
the exact sums), 0.23 s with the auto Y/M shifts and 0.22 s with film or
print gamma ≠ 1. Loading the script, once per ART session, takes about
0.4 s.

## Files

- `spektrafilm_model.py`: loads the data and holds a numpy reference model
  of the pipeline. The model matches the negs CPU pipeline to about 1e-7.
- `spektrafilm_template.ctl`: the CTL code. The generator fills in its
  `@@...@@` placeholders.
- `spektrafilm_mkctl.py`: the generator. It writes `data/luts/spektrafilm.ctl`
  (the code and the parameters) and `data/luts/_spektrafilm_data.ctl` (the
  data tables, about 11 MB), which the script imports. ART adds the
  script's folder to the module search path, and does not list
  `_spektrafilm_data.ctl` as a LUT because it has no `@ART-label`.
- `spektrafilm_test.py`: the checks (see below).
- `spektrafilm_extract_constants.py`: extracts from the negs sources the
  constants compiled into the negs binaries (CMFs, illuminants, CAT
  matrices, colourspaces). It writes `spektrafilm_constants.json`.

## Requirements

- A negs installation. By default the tools use the app bundle,
  `/Applications/Negs.app`: the command line in `Contents/MacOS` and the data
  in `Contents/Resources/data`. Use `--negs-bin` and `--negs-data` to
  point elsewhere.
- Python 3.11 or later, with numpy and tifffile.
- For the `ctl` test: `ctlrender` and the OpenEXR Python module.

The per-film tc tables (film raw exposure as a function of chromaticity) are
extracted by running the negs command line with `SPEKTRAFILM_DUMP_TC_LUT`.
Pass `--cache-dir` to keep them between runs.

## Regenerating

    python3 tools/spektrafilm_ctl/spektrafilm_mkctl.py --cache-dir /tmp/tccache

Fitting the print sums of all the film and paper pairs takes about 15
minutes.

Options:
- `--films` and `--papers` select the stocks, as comma-separated profile
  names.
- `--tc-size` sets the resolution of the tc tables. The default, 96, gives a
  data file of about 7 MB; 128 lowers the error of the tc lookup a little
  (ΔE00 0.004 instead of 0.007 on average, at most 1.0 instead of 1.15) for
  a data file of about 11 MB.
- `--terms` sets the number of terms of the approximated spectral sums
  (default 12).
- `--lut-size` sets the `@ART-lut` dimension. The default, 36, takes about
  0.17 s to bake; 64 takes about 0.9 s.

## Tests

    python3 tools/spektrafilm_ctl/spektrafilm_test.py negs --cache-dir /tmp/tccache
    python3 tools/spektrafilm_ctl/spektrafilm_test.py ctl --cache-dir /tmp/tccache
    python3 tools/spektrafilm_ctl/spektrafilm_test.py approx --cache-dir /tmp/tccache

- `negs` compares the numpy model with the negs command line, stage by
  stage, on a set of test colours, films, papers and parameters. Expected:
  output errors of about 1e-7.
- `ctl` generates the script (about 15 minutes, for the fits), runs it with
  `ctlrender` and compares it with the model with the same tables and
  approximations. Expected: relative errors of about 1e-4 or less, at
  float32 precision (the tolerance is 2e-4: the sums of weighted terms of
  mixed sign lose a little precision in float32). It also reports the
  difference from exact negs, as ΔE00: about 0.01 on average.
- `approx` measures the visual difference (ΔE00) between the approximated and
  the exact model, for all the films and papers with four parameter sets, on
  a 17³ lattice of the LUT (about 15 minutes).
