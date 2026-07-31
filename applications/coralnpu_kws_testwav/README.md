# Coral NPU WAV KWS

This application runs keyword spotting over an embedded WAV file. It uses the
same 15,840-sample NPU window, 8,960-sample hop, ring buffer, 512-sample CPU
copy bursts, and NPU firmware manifest as `coralnpu_kws_live`.

The WAV must be uncompressed PCM, mono, 16 kHz, and 16-bit. Results are held
until the complete file has been processed. The UART summary lists only the
windows whose winning class is `yes`, together with the dequantized `yes`
confidence.

## Build with the default WAV

```sh
west build -b opentitan_earlgrey applications/coralnpu_kws_testwav \
  -d build_coralnpu_kws_testwav
```

## Select another WAV

Pass an absolute path, or a path relative to this application directory:

```sh
west build -b opentitan_earlgrey applications/coralnpu_kws_testwav \
  -d build_coralnpu_kws_testwav --pristine -- \
  -DKWS_WAV_FILE=/absolute/path/to/another.wav
```

Changing the selected audio requires rebuilding and reflashing the CPU
application. Only complete 990 ms windows are processed; a final partial
window is reported as ignored tail samples.
