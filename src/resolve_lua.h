// generated from resolve/ClipperImport.lua (installed into DaVinci Resolve by "To DaVinci")
#pragma once
static const char kResolveLua[] = R"LUA(-- Clipper Import (installed by Clipper into Resolve's Scripts > Utility menu)
-- Places the clip(s) you sent from Clipper at the playhead of the current timeline: the video on V1, and every recorded audio
-- device as its own stereo track below it, lined up, each clip named after its device (empty "Audio N" tracks get the name too).
-- Several clips: one after another from the playhead, in recording order. The timeline is set to the clip's frame rate
-- (an empty one is changed; one that already has clips at another rate gets a new "Clipper <fps> fps" timeline instead).
local resolve = Resolve()
local project = resolve:GetProjectManager():GetCurrentProject()
if not project then print("Clipper: open a project first") return end
local mp = project:GetMediaPool()
local handoff = (os.getenv("APPDATA") or "") .. "\\Clipper\\resolve_import.txt"
local f = io.open(handoff, "rb")
if not f then print("Clipper: nothing to import - press 'To DaVinci' in Clipper first") return end
local clips, cur = {}, nil
for line in f:lines() do
  line = line:gsub("\r$", "")
  local kind, a, b = line:match("^(%u+)|([^|]*)|?(.*)$")
  if kind == "CLIP" then local cf, cs = b:match("^([%d%.]+)|([%d%.]+)"); cur = {video = a, tracks = {}, fps = tonumber(cf or ""), sec = tonumber(cs or "")}
    if cur.fps and cur.fps <= 0 then cur.fps = nil end; if cur.sec and cur.sec <= 0 then cur.sec = nil end; table.insert(clips, cur)
  elseif kind == "TRACK" and cur then table.insert(cur.tracks, {path = a, name = b}) end
end
f:close()
if #clips == 0 then print("Clipper: nothing to import") return end

local function norm(p) return (p or ""):gsub("/", "\\"):lower() end
local function num(s) local t = tostring(s or ""):gsub(",", ""); return tonumber(t:match("[%d%.]+")) end
local function base(p) return norm(p):match("([^\\]+)$") or norm(p) end
-- Resolve's Lua hands lists back in more than one shape (items as values, or as keys with numbers as values): take the objects
local function objs(t) local o = {}; if type(t) ~= "table" then return o end
  for k, v in pairs(t) do if type(v) ~= "number" and type(v) ~= "string" and type(v) ~= "boolean" then table.insert(o, v)
    elseif type(k) ~= "number" and type(k) ~= "string" then table.insert(o, k) end end
  return o end
local function cnt(t) return #objs(t) end
local function log(...) local n, a, t = select("#", ...), {...}, {}; for i = 1, n do t[i] = tostring(a[i]) end; print("Clipper: " .. table.concat(t, " ")) end
-- place one clip: exactly (record frame, track, video/audio only) if this Resolve accepts it, else simpler forms
local function place(item, s0, e0, recF, track, mtype, what)
  local tries = {
    {mediaPoolItem = item, startFrame = s0, endFrame = e0, recordFrame = recF, trackIndex = track, mediaType = mtype},
    {mediaPoolItem = item, startFrame = s0, endFrame = e0 + 1, recordFrame = recF, trackIndex = track, mediaType = mtype},
    {mediaPoolItem = item, startFrame = s0, endFrame = e0, recordFrame = recF, trackIndex = track},
    {mediaPoolItem = item, startFrame = s0, endFrame = e0, recordFrame = recF},
  }
  for k, ci in ipairs(tries) do
    local ok, r = pcall(function() return mp:AppendToTimeline({ci}) end)
    if ok and cnt(r) > 0 then if k > 1 then log(what, "placed with fallback", k) end return r end
  end
  local ok, r = pcall(function() return mp:AppendToTimeline({item}) end)   -- last resort: at the end of the timeline
  if ok and cnt(r) > 0 then log(what, "couldn't go at the playhead - appended at the end") return r end
  log(what, "could not be placed (frames", s0, e0, "record", recF, "track", track, ")")
  return nil
end

-- 1) bring every file into the media pool (no timeline needed for this)
-- by full path only: a same-named file from another folder (an earlier import of a copy of the clip) is a different file
local function findIn(items, p)
  local want = norm(p)
  for _, it in ipairs(items) do local fp = it:GetClipProperty("File Path"); if fp and norm(fp) == want then return it end end
  return nil
end
for _, c in ipairs(clips) do
  local paths = {c.video}
  for _, t in ipairs(c.tracks) do table.insert(paths, t.path) end
  local items = objs(mp:ImportMedia(paths) or {})
  local okF, cl = pcall(function() return mp:GetCurrentFolder():GetClipList() end)   -- plus an earlier import of the same files
  if okF then for _, it in ipairs(objs(cl)) do table.insert(items, it) end end
  log("imported", #items, "media pool item(s) for", base(c.video))
  local function get(p) local it = findIn(items, p); if it then return it end
    for _, x in ipairs(objs(mp:ImportMedia({p}) or {})) do table.insert(items, x) end      -- once more on its own
    return findIn(items, p) end
  c.v = get(c.video)
  for _, t in ipairs(c.tracks) do t.item = get(t.path); if not t.item then log("missing in the media pool:", t.path) end end
  if not c.v then print("Clipper: Resolve couldn't import " .. c.video) end
end

-- 2) the timeline, at the clip's frame rate (Resolve only takes its standard rates: the nearest one)
local rates = {23.976, 24, 25, 29.97, 30, 47.952, 48, 50, 59.94, 60, 72, 95.904, 96, 100, 119.88, 120}
local function snap(f) local b, d = nil, 1e9; for _, r in ipairs(rates) do if math.abs(r - f) < d then b, d = r, math.abs(r - f) end end; return b end
local function rs(r) local s = string.format("%.3f", r):gsub("0+$", ""):gsub("%.$", ""); return s end
local want = nil
for _, c in ipairs(clips) do if c.v then local f0 = c.fps or num(c.v:GetClipProperty("FPS"));   -- Clipper's own rate first: Resolve misreads high-fps clips
 if f0 and f0 > 0 then want = snap(f0) break end end end
local function tlFps(t) return num(t:GetSetting("timelineFrameRate")) or num(project:GetSetting("timelineFrameRate")) or 60 end
local function isEmpty(t)
  for _, k in ipairs({"video", "audio"}) do for i = 1, (t:GetTrackCount(k) or 0) do if cnt(t:GetItemListInTrack(k, i)) > 0 then return false end end end
  return true
end
local function setFps(t, r)                                       -- only works while the timeline is empty
  if math.abs(tlFps(t) - r) < 0.01 then return true end
  pcall(function() t:SetSetting("useCustomSettings", "1") end)
  pcall(function() t:SetSetting("timelineFrameRate", rs(r)) end)
  return math.abs(tlFps(t) - r) < 0.01
end
local function newTimeline(r)
  if r and not project:GetCurrentTimeline() then pcall(function() project:SetSetting("timelineFrameRate", rs(r)) end) end
  local nm = r and ("Clipper " .. rs(r) .. " fps") or "Clipper"
  local t = mp:CreateEmptyTimeline(nm) or mp:CreateEmptyTimeline(nm .. " " .. os.date("%H-%M-%S"))
  if t then project:SetCurrentTimeline(t); if r then setFps(t, r) end end
  return t
end
local tl = project:GetCurrentTimeline()
if not tl then tl = newTimeline(want)
elseif want and math.abs(tlFps(tl) - want) >= 0.01 then
  if isEmpty(tl) then
    if setFps(tl, want) then log("timeline set to", rs(want), "fps") else log("couldn't change this timeline to", rs(want), "fps") end
  else
    log("the open timeline is", rs(tlFps(tl)), "fps and already has clips (Resolve can't change it then): making a new", rs(want), "fps timeline")
    tl = newTimeline(want) or tl
  end
end
if not tl then print("Clipper: couldn't open or make a timeline") return end
-- the playback rate too (a 120 fps timeline played at the project's 24 fps stutters and crackles); this one can change any time
do
  local r = tlFps(tl)
  local function pb(t) return num(t:GetSetting("timelinePlaybackFrameRate")) end
  local cur = pb(tl) or num(project:GetSetting("timelinePlaybackFrameRate"))
  if not cur or math.abs(cur - r) >= 0.01 then
    pcall(function() tl:SetSetting("useCustomSettings", "1") end)
    pcall(function() tl:SetSetting("timelinePlaybackFrameRate", rs(r)) end)
    local now = pb(tl)
    if not now or math.abs(now - r) >= 0.01 then pcall(function() project:SetSetting("timelinePlaybackFrameRate", rs(r)) end); now = num(project:GetSetting("timelinePlaybackFrameRate")) end
    if now and math.abs(now - r) < 0.01 then log("playback frame rate set to", rs(r), "fps (was", cur, ")")
    else log("couldn't set the playback frame rate to", rs(r), "fps (it's", now, ") - set it in Timeline Settings > Format") end
  end
end
resolve:OpenPage("edit")
local fps = tlFps(tl)
local nominal = math.floor(fps + 0.5)
local function tcFrames(tc)
  local h, m, s, fr = tostring(tc or ""):match("(%d+)[:;](%d+)[:;](%d+)[:;](%d+)")
  if not h then return tl:GetStartFrame() end
  return ((tonumber(h) * 60 + tonumber(m)) * 60 + tonumber(s)) * nominal + tonumber(fr)
end
local rec = tcFrames(tl:GetCurrentTimecode())

-- 3) place them, one after another from the playhead (Clipper sends them in the order they were recorded)
for _, c in ipairs(clips) do
  local v = c.v
  if v then
    local vf = num(v:GetClipProperty("Frames")) or 1
    local vfps = num(v:GetClipProperty("FPS")) or fps
    local len = c.sec and math.floor(c.sec * fps + 0.5) or math.floor(vf / vfps * fps + 0.5)
    local placed = {}
    log("video", vf, "frames at", vfps, "fps; timeline", fps, "fps; playhead frame", rec)
    if tl:GetTrackCount("video") < 1 then tl:AddTrack("video") end
    if #c.tracks == 0 then                                         -- no WAVs (other audio format): video with its own audio
      local r = place(v, 0, vf - 1, rec, 1, nil, "video")
      if r then for _, x in ipairs(objs(r)) do table.insert(placed, x) end end
      for _, x in ipairs(placed) do local okD, d = pcall(function() return x:GetDuration() end); d = okD and tonumber(d) or nil; if d and d > 0 then len = d; break end end
    else
      while tl:GetTrackCount("audio") < #c.tracks do tl:AddTrack("audio", "stereo") end
      local r = place(v, 0, vf - 1, rec, 1, 1, "video")
      if r then for _, x in ipairs(objs(r)) do table.insert(placed, x) end end
      -- the audio gets exactly the video's length on the timeline (Resolve's frame count / fps of a high-fps clip can't be trusted)
      for _, x in ipairs(placed) do local okD, d = pcall(function() return x:GetDuration() end); d = okD and tonumber(d) or nil
        if d and d > 0 then if math.abs(d - len) > 1 then log("video is", d, "timeline frames (expected", len, ") - using that") end; len = d; break end end
      for i, t in ipairs(c.tracks) do
        local a = t.item
        if a then
          a:SetClipProperty("Clip Name", t.name)
          -- an audio file's start / end count in its own frame units (not the timeline's), and Clipper writes each WAV exactly
          -- as long as the video: the whole WAV is placed
          local af, afps = num(a:GetClipProperty("Frames")), num(a:GetClipProperty("FPS"))
          local e = af and af > 0 and (af - 1) or (afps and math.max(1, math.floor(len / fps * afps + 0.5)) - 1) or (len - 1)
          log(t.name, ":", af, "frames at", afps, "fps -> source 0 -", e)
          local r2 = place(a, 0, e, rec, i, 2, t.name)
          if r2 then for _, x in ipairs(objs(r2)) do table.insert(placed, x) end end
          local tn = tl:GetTrackName("audio", i) or ""
          if tn == "" or tn:match("^Audio %d+$") or tn:match("^A%d+$") then tl:SetTrackName("audio", i, t.name) end
        end
      end
    end
    if #placed > 1 then pcall(function() tl:SetClipsLinked(placed, true) end) end
    rec = rec + len
  end
end
os.remove(handoff .. ".done"); os.rename(handoff, handoff .. ".done")
print("Clipper: imported " .. #clips .. " clip(s)")
)LUA";
