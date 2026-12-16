// The settings packet and snapshot format must match on every frontend.
// Include in the frontend's anonymous namespace after the emulator headers.
Bytes CaptureSettings()
{
    Bytes data;
    util::Put8(data, 1); // settings format
    util::Put8(data, Settings.PAL);
    util::Put32(data, Settings.SuperFXClockMultiplier);
    util::Put8(data, Settings.OverclockMode);
    util::Put8(data, Settings.MaxSpriteTilesPerLine);
    util::Put8(data, Settings.BlockInvalidVRAMAccessMaster);
    util::Put8(data, Settings.BlockInvalidVRAMAccess);
    util::Put8(data, Settings.SeparateEchoBuffer);
    util::Put8(data, Settings.InterpolationMethod);
    return data;
}

bool ApplySettings(const Bytes& data)
{
    util::Reader reader(data);
    if (reader.Get8() != 1 || reader.Get8() != Settings.PAL) return false;
    const uint32 fx = reader.Get32();
    const int mode = reader.Get8(), tiles = reader.Get8();
    const int master = reader.Get8(), block = reader.Get8(), echo = reader.Get8(), interpolation = reader.Get8();
    if (!reader.AtEnd() || !fx || fx > 1000 || mode > 3 || (tiles != 34 && tiles != 128) ||
        master > 1 || block > 1 || echo > 1 || interpolation > 4) return false;
    static const int clocks[][3] = {{6,8,12}, {6,6,12}, {4,5,8}, {3,4,6}};
    Settings.SuperFXClockMultiplier = fx;
    Settings.OverclockMode = mode;
    Settings.OneClockCycle = clocks[mode][0];
    Settings.OneSlowClockCycle = clocks[mode][1];
    Settings.TwoClockCycles = clocks[mode][2];
    Settings.MaxSpriteTilesPerLine = tiles;
    Settings.BlockInvalidVRAMAccessMaster = master;
    Settings.BlockInvalidVRAMAccess = block;
    Settings.SeparateEchoBuffer = echo;
    Settings.InterpolationMethod = interpolation;
    return true;
}

bool SaveState(uint32_t, Bytes& state)
{
    const bool8 screenshots = Settings.SnapshotScreenshots;
    Settings.SnapshotScreenshots = false;
    state.resize(S9xFreezeSize());
    const bool ok = !state.empty() && state.size() <= kStateLimit &&
        S9xFreezeGameMem(state.data(), (uint32)state.size());
    Settings.SnapshotScreenshots = screenshots;
    return ok;
}

bool LoadState(const Bytes& state, bool local)
{
    const bool8 fast = Settings.FastSavestates;
    Settings.FastSavestates = local;
    const int result = S9xUnfreezeGameMem(state.data(), (uint32)state.size());
    Settings.FastSavestates = fast;
    return result == SUCCESS;
}
