import subprocess
from pathlib import Path

from test_config_persistence import compile_c


def test_hd_sprite_sheet_and_composite(tmp_path):
    """The HD player sprite path: sheet parse, OAM-derived box, palette colours
    and buffer bounds, driven on a synthetic PPU (no cartridge needed)."""
    repo = Path(__file__).resolve().parents[1]
    exe = tmp_path / "test_hdsprite.exe"
    compile_c(
        exe,
        repo,
        [repo / "tests/test_hdsprite.c"],
        [
            repo / "ISSDNative",
            repo / "deps/snesrecomp/runner/src",
            repo / "deps/snesrecomp/runner/src/snes",
        ],
    )
    result = subprocess.run(
        [str(exe), str(repo / "hdsheet" / "hdsprites.dat")],
        capture_output=True,
        text=True,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    assert "passed" in result.stdout, result.stdout


def test_hd_sprite_asset_is_present():
    repo = Path(__file__).resolve().parents[1]
    asset = repo / "hdsheet" / "hdsprites.dat"
    assert asset.exists(), "hdsheet/hdsprites.dat must ship with the repo"
    head = asset.read_bytes()[:24]
    assert head[:4] == b"HDS1"
    fw, fh, dirs, phases = (int.from_bytes(head[4 + i * 2:6 + i * 2], "little")
                            for i in range(4))
    assert (fw, fh, dirs, phases) == (224, 264, 8, 6)
    assert asset.stat().st_size == 24 + fw * fh * dirs * phases
