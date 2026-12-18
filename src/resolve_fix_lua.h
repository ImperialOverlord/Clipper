// generated from resolve/ClipperFixAudio.lua (installed into DaVinci Resolve by Clipper)
#pragma once
static const char kResolveFixLua[] = R"LUA(-- Clipper Fix Audio (installed by Clipper into Resolve's Scripts > Utility menu; give it a shortcut in Keyboard Customization)
-- Put the playhead over a Clipper clip on the timeline (moved, trimmed, its audio deleted or offline - whatever) and run it:
-- Clipper (running in the background) makes that clip's track WAVs again, cut to exactly the part of the clip that's on the
-- timeline, mics synced, and they're placed right under it - one track per device, named after it, linked to the video -
-- the way To DaVinci placed them. The clip's old audio (its WAVs, or audio linked to it) under it is replaced.
local resolve = Resolve()
local project = resolve:GetProjectManager():GetCurrentProject()
if not project then print("Clipper: open a project first") return end
local tl = project:GetCurrentTimeline()
if not tl then print("Clipper: open a timeline first") return end
local mp = project:GetMediaPool()

local function norm(p) return (p or ""):gsub("/", "\\"):lower() end
local function num(s) local t = tostring(s or ""):gsub(",", ""); return tonumber(t:match("[%d%.]+")) end
local function base(p) return norm(p):match("([^\\]+)$") or norm(p) end
local function stemOf(p) return (base(p):gsub("%.[^%.]*$", "")) end
local function objs(t) local o = {}; if type(t) ~= "table" then return o end
  for k, v in pairs(t) do if type(v) ~= "number" and type(v) ~= "string" and type(v) ~= "boolean" then table.insert(o, v)
    elseif type(k) ~= "number" and type(k) ~= "string" then table.insert(o, k) end end
  return o end
local function cnt(t) return #objs(t) end
local function log(...) local n, a, t = select("#", ...), {...}, {}; for i = 1, n do t[i] = tostring(a[i]) end; print("Clipper: " .. table.concat(t, " ")) end
local function sleep(s)
  if bmd and bmd.wait then local ok = pcall(bmd.wait, s); if ok then return end end
  local t = os.clock() + s; while os.clock() < t do end
end
local function place(item, s0, e0, recF, track, mtype, what)
  local tries = {
    {mediaPoolItem = item, startFrame = s0, endFrame = e0, recordFrame = recF, trackIndex = track, mediaType = mtype},
    {mediaPoolItem = item, startFrame = s0, endFrame = e0 + 1, recordFrame = recF, trackIndex = track, mediaType = mtype},
    {mediaPoolItem = item, startFrame = s0, endFrame = e0, recordFrame = recF, trackIndex = track},
  }
  for k, ci in ipairs(tries) do
    local ok, r = pcall(function() return mp:AppendToTimeline({ci}) end)
    if ok and cnt(r) > 0 then if k > 1 then log(what, "placed with fallback", k) end return r end
  end
  log(what, "could not be placed (record frame", recF, "track", track, ")")
  return nil
end

-- 1) the video clip under the playhead (the top-most one)
local fps = num(tl:GetSetting("timelineFrameRate")) or num(project:GetSetting("timelineFrameRate")) or 60
local nominal = math.floor(fps + 0.5)
local function tcFrames(tc)
  local h, m, s, fr = tostring(tc or ""):match("(%d+)[:;](%d+)[:;](%d+)[:;](%d+)")
  if not h then return nil end
  return ((tonumber(h) * 60 + tonumber(m)) * 60 + tonumber(s)) * nominal + tonumber(fr)
end
local ph = tcFrames(tl:GetCurrentTimecode())
if not ph then print("Clipper: couldn't read the playhead position") return end
local vid, vpath = nil, nil
for t = tl:GetTrackCount("video"), 1, -1 do
  for _, it in ipairs(objs(tl:GetItemListInTrack("video", t))) do
    local s, e = it:GetStart(), it:GetEnd()
    if s and e and ph >= s and ph < e then
      local okM, mpi = pcall(function() return it:GetMediaPoolItem() end)
      local p = okM and mpi and mpi:GetClipProperty("File Path") or ""
      if p ~= "" then vid, vpath = it, p break end
    end
  end
  if vid then break end
end
if not vid then print("Clipper: no video clip under the playhead") return end
local s0, e0 = vid:GetStart(), vid:GetEnd()
local dur = e0 - s0
local off = 0; do local ok, o = pcall(function() return vid:GetLeftOffset() end); if ok and tonumber(o) then off = tonumber(o) end end
local fromSec, lenSec = off / fps, dur / fps
log("clip under the playhead:", vpath, "- timeline frames", s0, "to", e0, "(starts", string.format("%.3f", fromSec), "s into the clip)")

-- 2) ask Clipper for its WAVs (cut to this range, mics synced)
local dir = (os.getenv("APPDATA") or "") .. "\\Clipper"
local id = tostring(os.time()) .. tostring(math.random(100000, 999999))
local req = dir .. "\\resolve_fix_request.txt"
local f = io.open(req .. ".tmp", "wb")
if not f then print("Clipper: can't write to " .. dir .. " - is Clipper installed?") return end
f:write(string.format("FIX|%s|%s|%.6f|%.6f\n", id, vpath, fromSec, lenSec)); f:close()
os.remove(req); os.rename(req .. ".tmp", req)
local ans = dir .. "\\resolve_fix_" .. id .. ".txt"
local lines, done = {}, false
for _ = 1, 600 do                                                  -- up to a minute (a long recording takes a few seconds)
  local g = io.open(ans, "rb")
  if g then local txt = g:read("*a") or ""; g:close()
    if txt:find("END") then for l in txt:gmatch("[^\r\n]+") do table.insert(lines, l) end; done = true; break end end
  sleep(0.1)
end
os.remove(ans)
if not done then os.remove(req); print("Clipper: no answer from Clipper - is it running? (it makes the WAVs)") return end
local tracks = {}
for _, l in ipairs(lines) do
  local k, a, b = l:match("^(%u+)|([^|]*)|?(.*)$")
  if k == "TRACK" then table.insert(tracks, {path = a, name = b})
  elseif k == "ERR" then print("Clipper: " .. a)
  elseif k == "SYNC" then log("mics lined up:", a) end
end
if #tracks == 0 then return end

-- 3) the clip's old audio under it goes: audio linked to it, and any of this clip's WAVs overlapping it
local stem = stemOf(vpath)
local old, seen = {}, {}
local function add(it) local k = tostring(it); if not seen[k] then seen[k] = true; table.insert(old, it) end end
do local ok, li = pcall(function() return vid:GetLinkedItems() end)
  if ok then for _, it in ipairs(objs(li)) do local okT, ty = pcall(function() return it:GetTrackTypeAndIndex() end)
    if okT and type(ty) == "table" and ty[1] == "audio" then add(it) end end end end
for a = 1, tl:GetTrackCount("audio") do
  for _, it in ipairs(objs(tl:GetItemListInTrack("audio", a))) do
    local s, e = it:GetStart(), it:GetEnd()
    if s and e and s < e0 and e > s0 then
      local okM, mpi = pcall(function() return it:GetMediaPoolItem() end)
      local p = okM and mpi and mpi:GetClipProperty("File Path") or ""
      local nm = base(p); if nm == "" then local okN, n2 = pcall(function() return it:GetName() end); nm = okN and norm(n2) or "" end
      if nm:sub(1, #stem) == stem then add(it) end
    end
  end
end
if #old > 0 then local ok = pcall(function() return tl:DeleteClips(old, false) end); log("removed", #old, "old audio clip(s) of it", ok and "" or "(failed)") end

-- 4) the new WAVs, right under it
local paths = {}; for _, t in ipairs(tracks) do table.insert(paths, t.path) end
local items = objs(mp:ImportMedia(paths) or {})
local okF, cl = pcall(function() return mp:GetCurrentFolder():GetClipList() end)
if okF then for _, it in ipairs(objs(cl)) do table.insert(items, it) end end
local function findIn(p) local w = norm(p); for _, it in ipairs(items) do local fp = it:GetClipProperty("File Path"); if fp and norm(fp) == w then return it end end end
while tl:GetTrackCount("audio") < #tracks do tl:AddTrack("audio", "stereo") end
local placed = {vid}
for i, t in ipairs(tracks) do
  local a = findIn(t.path)
  if not a then log("missing in the media pool:", t.path)
  else
    a:SetClipProperty("Clip Name", t.name)
    local af = num(a:GetClipProperty("Frames"))
    local e = af and af > 0 and (af - 1) or (dur - 1)
    local r = place(a, 0, e, s0, i, 2, t.name)
    if r then for _, x in ipairs(objs(r)) do table.insert(placed, x) end end
    local tn = tl:GetTrackName("audio", i) or ""
    if tn == "" or tn:match("^Audio %d+$") or tn:match("^A%d+$") then tl:SetTrackName("audio", i, t.name) end
  end
end
if #placed > 1 then pcall(function() tl:SetClipsLinked(placed, true) end) end

-- 5) the clip's old WAVs leave the media pool too: ones whose file is gone (offline), and earlier versions nothing uses now
local keep = {}; for _, t in ipairs(tracks) do keep[norm(t.path)] = true end
local function exists(p) local h = io.open(p, "rb"); if h then h:close(); return true end; return false end
local stale = {}
local function walk(folder, depth)
  if not folder or depth > 20 then return end
  for _, it in ipairs(objs(folder:GetClipList())) do
    local okP, fp = pcall(function() return it:GetClipProperty("File Path") end)
    fp = okP and fp or ""
    local nm = base(fp)
    if fp ~= "" and not keep[norm(fp)] and nm:sub(1, #stem) == stem and nm:match("%.wav$") then
      local okU, u = pcall(function() return it:GetClipProperty("Usage") end)
      local used = okU and num(u) or nil
      if not exists(fp) or used == 0 then table.insert(stale, it) end
    end
  end
  local okS, subs = pcall(function() return folder:GetSubFolderList() end)
  if okS then for _, sf in ipairs(objs(subs)) do walk(sf, depth + 1) end end
end
walk(mp:GetRootFolder(), 0)
if #stale > 0 then local ok = pcall(function() return mp:DeleteClips(stale) end); log("removed", #stale, "old WAV(s) of it from the media pool", ok and "" or "(failed)") end
print("Clipper: fixed the audio of " .. base(vpath) .. " (" .. (#placed - 1) .. " track(s))")
)LUA";
