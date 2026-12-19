-- mod-version:3
-- A private profile per phone document. No ADB commands or destination paths
-- come from the editor. The host binds those before starting this process.
local core = require "core"
local Doc = require "core.doc"
local View = require "core.docview"
local style = require "core.style"
local function read(path)
  local f = io.open(path, "rb")
  if not f then return end
  local data = f:read("*a")
  f:close()
  return data
end
local function write(path, data)
  local f = assert(io.open(path, "wb"))
  assert(f:write(data))
  assert(f:close())
end
local dir = USERDIR .. PATHSEP .. ".." .. PATHSEP
local target = assert(read(USERDIR .. PATHSEP .. "target"))
local file = assert(system.absolute_path(ARGS[2]))
local initial = assert(read(file))
local eol = initial:sub(-1) == "\n"
initial = nil
local prefs = assert(read(USERDIR .. PATHSEP .. "appearance"))
local zh = prefs:sub(1,2) == "zh"
local numbers = {}
for num in prefs:gmatch("%d+") do table.insert(numbers, tonumber(num)) end
local function color(i) return {numbers[i],numbers[i+1],numbers[i+2],255} end
local accent, surface, ink = color(2), color(5), color(8)
local function mix(tone, n)
  local c = {0,0,0,255}
  for i=1,3 do c[i]=math.floor(surface[i]*(1-n)+tone[i]*n) end
  return c
end
style.background, style.background2, style.background3 = surface, mix(ink,.05), mix(ink,.08)
style.text, style.accent, style.caret = ink, accent, accent
style.dim, style.divider, style.line_number = mix(ink,.6), mix(ink,.18), mix(ink,.66)
style.selection, style.line_highlight, style.line_number2 = mix(accent,.24), mix(accent,.07), accent
style.syntax.normal, style.syntax.symbol, style.syntax.keyword = ink, ink, accent
if numbers[1] == 0 then
  local common = require "core.common"
  for k,v in pairs {keyword2="#92400e",number="#9d174d",literal="#9d174d",
      string="#166534",operator="#075985",["function"]="#075985",comment="#526070"} do
    style.syntax[k] = {common.color(v)}
  end
end
for _,path in ipairs {
    (os.getenv("WINDIR") or "C:/Windows").."/Fonts/msyh.ttc",
    "/System/Library/Fonts/PingFang.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"} do
  if system.get_file_info(path) and renderer.font.group then
    for _,key in ipairs {"font","code_font"} do
      local ok,group = pcall(function()
        return renderer.font.group({style[key], renderer.font.load(path,15*SCALE)})
      end)
      if ok then style[key]=group end
    end
    break
  end
end
local function msg(c,e) return zh and c or e end
local state = ""
local function bound(doc)
  return doc.abs_filename and system.absolute_path(doc.abs_filename)==file
end
local old_name, old_filename = View.get_name, View.get_filename
function View:get_name()
  if bound(self.doc) then return target:match("[^/]+$") .. (self.doc:is_dirty() and "*" or "") end
  return old_name(self)
end
function View:get_filename()
  if bound(self.doc) then return target .. (self.doc:is_dirty() and "*" or "") .. state end
  return old_filename(self)
end

local issued, acknowledged = 0, 0
local save = Doc.save
function Doc:save(...)
  local linked = bound(self)
  save(self,...)
  if not linked or not bound(self) then return end -- Save As stays local
  local data = assert(read(file))
  -- Lite XL always appends a newline, even to an empty file.
  if not eol then
    data = data:gsub("\r?\n$", "")
    write(file,data)
  end
  if read(dir.."closed") then
    state = msg("  ·  仅本地草稿","  ·  Local draft only")
    core.error("%s",state.." "..file)
    return
  end
  local n = issued + 1
  write(dir.."pending",data)
  assert(os.rename(dir.."pending",dir.."save-"..n))
  issued=n
  state=msg("  ·  正在同步","  ·  Syncing")
end

core.add_thread(function()
  local since
  while true do
    if acknowledged < issued then
      since=since or system.get_time()
      local result=read(dir.."ack-"..(acknowledged+1))
      if result then
        acknowledged=acknowledged+1
        since=nil
        if acknowledged==issued then
          if result=="ok" then
            state=msg("  ·  已保存到手机","  ·  Saved to phone")
            core.log("%s",state)
          else
            state=msg("  ·  未同步，请检查连接或文件冲突","  ·  Not synced. Check connection or conflict")
            core.error("%s",state.." "..file)
          end
        end
      elseif system.get_time()-since>15 then
        state=msg("  ·  手机未确认，已保存本地草稿","  ·  Unconfirmed. Local draft saved")
      end
    end
    if read(dir.."closed") then
      state=msg("  ·  Dny 已关闭，仅保存本地草稿","  ·  Dny closed. Local draft only")
      break
    end
    coroutine.yield(0.3)
  end
end)
write(dir.."ready","1")
