# Samples Browser for LMMS (rev2)

Samples Browser scans a selected folder for readable WAV audio files, displays their audio properties, and draws a waveform for the selected sample. It is available as a standalone Qt application and as an LMMS tool plugin.

## Features

- Scan a folder for `.wav` files. Use **Open Folder**, double-click the waveform area, or press **F5** to choose a folder and scan it. Only WAV files with a supported, readable audio header are listed.
- View each sample's file name, size in KB, sample rate, channel count, bit depth, and duration in milliseconds.
- Sort the table by clicking a column header. Click the same header again to reverse the sort order.
- Select a table row to draw that sample's waveform. The waveform includes a center line and time ticks. Selecting a row starts playback automatically in both versions; use **Play Sound** to replay the selected sample.
- Use **Filter files...** to match file names, without case sensitivity.
- Toggle **[:05s+]** to show samples at least 5 seconds long (duration ≥ 5,000 ms). Toggle **[500kb+]** to show samples larger than 500 KiB (strictly more than 500 × 1,024 bytes). These filters can be combined with each other and the file-name filter; a row must pass every active filter. Active filter buttons are blue. Press a button again to turn its filter off.
- Double-click a table row to show the selected sample's full path.
- The standalone **Import Sample** button displays a confirmation message. In the LMMS plugin, **Import Sample** adds the selected sample to the beat pattern editor as an audio file processor instrument.
- Use the table's Up/Down and Page Up/Page Down keys to change the selected sample. Press Enter to activate the selected row, or Escape to close the window.

## Standalone application

The standalone app uses Qt 6 Core, Gui, Widgets, Concurrent, and Multimedia.

### Build with CMake

From the repository root:

```sh
cmake -S . -B build
cmake --build build --config Release
```

Run `build/samples2` on single-configuration generators, or `build/Release/samples2.exe` on Visual Studio generators.

## LMMS plugin

The plugin is built as an independent part of LMMS. Make the plugin directory available at `LMMS/plugins/Samples2` (for example, by linking this repository's `plugin` directory there), enable `Samples2` in `LMMS/cmake/modules/PluginList.cmake`, and build LMMS. In LMMS, open **Tools > Samples Browser**.

```sh
ln -s /PATH/TO/samples-browser-rev2.lmms/plugin /PATH/TO/LMMS/plugins/Samples2
```

## Known limitations

- The scanner lists WAV files only; it does not recursively scan subfolders.
- Some samples may show an extra vertical line at the beginning or end of the waveform.
- The project currently depends on Qt 6 for the standalone application. LMMS supplies its own Qt setup for the plugin build.
