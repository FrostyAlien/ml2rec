# 4.4 Offline side (Python package)

[Design index](../design.md) · [Architecture](../design.md#architecture-and-cross-module-changes) · [Reading by task](../design.md#reading-by-task) · [All decisions](../design.md#8-decisions-in-dependency-order)

[Session](session.md) · [Decoding](encoding.md) · [Output needs](dependencies.md) · [Projection and sync](validity.md) · [Camera pose (18)](decisions/recording.md) · [World space and accuracy (21, 23)](decisions/coordinates-and-time.md)

- **Reader:** built on pyvrs. The API is modelled on projectaria_tools' data provider:
  - `get(stream, t_ns, domain, BEFORE | AFTER | CLOSEST)`, with Aria's defined behaviour before the first sample and after the last;
  - `iter_all()` returns every stream in `t_ns` order, with options to trim the start and end, subsample, and pick streams;
  - one table per stream, with CSV, npz and Parquet export, and interpolation of any column to other times (`ml2rec.sync`);
  - `sample.t(domain)` for monotonic, boottime, xr, unity and utc; later `sync:<peer>`. A receipt-time domain is not built;
  - a session folder that went on after a sleep reads as one timeline (`ml2rec.Session`).
- **Sync:** resample any stream onto another's timestamps. Continuous signals are interpolated (rotations by slerp), discrete ones use as-of lookup. Other domains convert through the time-pair stream.
- **Geometry:**
  - camera models: radial-tangential pinhole for RGB (built), and later for depth, fisheye for the world cameras;
  - `project()` returns NaN plus a flag when a point falls outside the image or field of view, as Aria's does;
  - the RGB camera's model per frame, since its intrinsics change;
  - pose chains;
  - the gaze point in the RGB videos, at the vergence distance (built, not yet verified on the headset); gaze ray intersection with the mesh or depth comes with those streams.
- **Health check, part of the core:** `ml2rec check <recording or folder>`, modelled on Aria's VRS health check.
  - **Thresholds:** named, versioned JSON threshold sets; exit codes 0 PASS, 1 WARN, 2 FAIL.
  - **Drops and timing:**
    - expected count measured from the first sample;
    - a drop is a gap more than 1.2× the period;
    - a rate more than ±10% off the nominal one is an error;
    - samples missing at the start and the end, and samples whose times are far from when the core got them.
  - **Short clips:** looser bands for sessions under 60 s.
  - **Expected gaps** are counted separately from drops: the app's pauses and losses of focus, the eye tracker's samples while the headset is off the head (where its unusable gaze is not judged either), the sleeps between the files of a session, start-up.
  - **ML2 additions:**
    - gaze duplicates, because the API returns only the latest sample;
    - clock-anchor residuals;
    - write lag.
  - Not built: a comparison of the recorded streams with the preset, and gaze accuracy and precision from the validation module.
  - **Output:** `summary.json`, and each gap in `drops.csv`.
- **Viewer:** Rerun, written new for this project, with Aria-style options (`--streams`, `--subsample`, `--skip-begin/end`). It shows gaze reprojected on images, 1D plots, and a 3D view of the head path, gaze rays, the rendered views and the cameras; the mesh comes with its stream. Each MP4 export (`ml2rec export-mp4`) writes a frame-to-`t_ns` table.
- **Later, if needed:**
  - an EgoBlur pass on RGB and world frames before data is shared.
