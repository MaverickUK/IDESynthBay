"""find_disk's match on the drive's name. No hardware."""
import pytest

from hddproto.host import is_our_drive

pytestmark = pytest.mark.sim


@pytest.mark.parametrize("name", [
    "IDE Synth Bay Media", "IDE      Synth Bay USB Device", "IDESynth Bay CD-ROM",
    "HDDSYNTH PROTO Media"])
def test_our_drive(name):
    assert is_our_drive(name)


@pytest.mark.parametrize("name", ["", "Samsung SSD 870 Media", "USB to IDE Bridge", "Generic IDE Disk"])
def test_another_drive(name):
    assert not is_our_drive(name)
