"""Streams as tables in files that other tools read."""

from __future__ import annotations

import csv
import re
import zipfile
from collections.abc import Sequence
from pathlib import Path

import numpy as np

from .reader import Recording


def file_names(labels: Sequence[str]) -> list[str]:
    """Stream labels as file names. A label comes from the file, so anything but letters, digits,
    `_` and `-` becomes `_`: no label can name a path."""
    names = [re.sub(r"[^A-Za-z0-9_-]", "_", label) for label in labels]
    if len(set(names)) < len(names):
        raise ValueError(f"the stream labels {list(labels)} do not make distinct file names")
    return names


def flat_columns(table: dict) -> dict[str, np.ndarray | list]:
    """A table with one column per number: `focal_length_px` becomes `focal_length_px_0`, `_1`."""
    out = {}
    for name, values in table.items():
        if isinstance(values, np.ndarray) and values.ndim > 1:
            for k, column in enumerate(values.reshape(len(values), -1).T):
                out[f"{name}_{k}"] = column
        else:
            out[name] = values
    return out


def _write_csv(path: Path, table: dict) -> None:
    columns = flat_columns(table)
    with open(path, "w", newline="") as f:
        out = csv.writer(f)
        out.writerow(columns)
        values = [v.tolist() if isinstance(v, np.ndarray) else v for v in columns.values()]
        out.writerows(zip(*values, strict=True))


def _write_npz(path: Path, table: dict) -> None:
    # As np.savez_compressed writes it, which cannot take a column named `file` (an app stream's).
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for key, values in table.items():
            with z.open(f"{key}.npy", "w") as f:
                np.lib.format.write_array(f, np.asarray(values))


def _write_parquet(path: Path, table: dict) -> None:
    try:
        import pyarrow as pa
        import pyarrow.parquet as pq
    except ImportError as e:
        raise ImportError("Parquet needs pyarrow: pip install 'ml2rec[parquet]'") from e
    pq.write_table(pa.table(flat_columns(table)), path)


WRITERS = {"csv": _write_csv, "npz": _write_npz, "parquet": _write_parquet}


def output_dir(path: str | Path) -> Path:
    """Where the tables of a recording go by default: `derived/tables` in its session folder, or
    the recording's own folder if it is not in one."""
    folder = Path(path).resolve().parent
    return folder / "derived" / "tables" if (folder / "session.json").exists() else folder


def export_tables(
    rec: Recording, out_dir: str | Path, fmt: str = "csv", streams: Sequence[str] | None = None
) -> list[Path]:
    """Writes one file per stream, with a row per sample, and returns the files.

    CSV and Parquet have one column per number, npz keeps vectors together. Pictures are left out.
    """
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    labels = [s.label for s in rec.streams] if streams is None else list(streams)
    paths = []
    for label, name in zip(labels, file_names(labels), strict=True):
        paths.append(out_dir / f"{name}.{fmt}")
        WRITERS[fmt](paths[-1], rec.samples(label))
    return paths
