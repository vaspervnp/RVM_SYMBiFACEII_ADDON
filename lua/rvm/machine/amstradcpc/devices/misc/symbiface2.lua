-- SYMBiFACE II for Retro Virtual Machine 2.x, Amstrad CPC 464/664/6128.
--
-- RVM loads this file because a machine (.rvm) lists it as a device:
--   devices : {
--     { class : 'rvm.machine.amstradcpc.devices.misc.symbiface2',
--       master : '<image file>',   -- optional: IDE master (.img, .hdf)
--       slave : '<image file>',    -- optional: IDE slave
--       mouse : true,              -- optional: the PS/2 mouse, default on
--       ram : true,                -- optional: the 512K RAM, default on
--       romSwitches : 126,         -- optional: ROMs 0-7 the CPC sees, one bit each, default 1-6
--       romJ2 : true }             -- optional: the CPC sees ROMs 8-31, default on
--   }
-- It emulates the board's IDE interface (&FD06-&FD0F), its real time clock (&FD14/&FD15), its
-- PS/2 mouse (&FD10), its 512K RAM and its 512K rewritable ROM (&FD11/&FD17). It works next to the M4 Board, the 1MB RAM expansion and the AMX mouse.
-- The emulation is native: symbiface2/sf2.dll (Windows) or symbiface2/sf2.so (Linux).

local ffi = require 'ffi'
local bit = require 'bit'
local h = require 'h'
local data = require 'h.data'
local device = require 'rvm.device'

local CLASS = 'rvm.machine.amstradcpc.devices.misc.symbiface2'
local NAME = 'SYMBiFACE II'

local WIN = ffi.os == 'Windows'
local SEP = WIN and '\\' or '/'
local here = debug.getinfo(1, 'S').source:gsub('^@', ''):match('^(.*[/\\])') or ('.' .. SEP)
local base = here .. 'symbiface2' .. SEP

ffi.cdef [[
  typedef struct { int z80, bankW, ram, bank, ramD, bankD, gate, romSel, pal, reset, mapper, inF, outF, tag; } rvmSf2Offsets;
  void* sf2Create(void);
  int sf2Attach(void* ctx, void* machine, const rvmSf2Offsets* o);
  unsigned int sf2SetImage(void* ctx, int unit, const char* path, char* err, int errLen);
  int sf2ReadOnly(void* ctx, int unit);
  int sf2CreateImage(const char* path, int sizeMB, char* err, int errLen);
  unsigned char* sf2Ram(void* ctx);
  void sf2SetRam(void* ctx, int on);
  unsigned int sf2GetState(void* ctx);
  void sf2SetState(void* ctx, unsigned int v);
  unsigned char* sf2Rom(void* ctx);
  void sf2RomChanged(void* ctx);
  unsigned int sf2RomUsed(void* ctx);
  void sf2RomSlots(void* ctx, unsigned int visible, unsigned int reserved);
  void sf2ClearRom(void* ctx, int slot);
  int sf2LoadRom(void* ctx, int slot, const char* path, char* err, int errLen);
  unsigned char* sf2RtcRam(void* ctx);
  double sf2GetRtcOffset(void* ctx);
  void sf2SetRtcOffset(void* ctx, double s);
  void sf2MouseEnable(void* ctx, int on);
  void sf2MouseMove(void* ctx, double dx, double dy);
  void sf2MouseButton(void* ctx, int b, int down);
  void sf2MouseWheel(void* ctx, int d);
]]

local lib = ffi.load(base .. (WIN and 'sf2.dll' or 'sf2.so'))

-- Struct offsets: ask LuaJIT for them, fall back to values read from RVM 2.x if a type is missing
local function off(ct, field, fallback)
  local ok, v = pcall(ffi.offsetof, ct, field)
  return (ok and v) or fallback
end
local function offsets(is6128)
  return ffi.new('rvmSf2Offsets', {
    z80 = off('amstradCPC464', 'z80', 0x98),
    bankW = off('amstradCPC464', 'bankW', 0xD0),
    ram = off('amstradCPC464', 'ram', 0xD8),
    bank = off('amstradCPC464', 'bank', 0xE8),
    ramD = off('amstradCPC464', 'ramD', 0x108),
    bankD = off('amstradCPC464', 'bankD', 0x118),
    gate = off('amstradCPC464', 'gateArray', 0x273),
    romSel = off('amstradCPC464', 'romSelect', 0x278),
    pal = is6128 and off('amstradCPC6128', 'pal', 0x448) or -1,
    reset = off('rvmMachine', 'reset', 0x10),
    mapper = off('rvmMachine', 'mapper', 0x48),
    inF = off('z80', 'in', 0x60),
    outF = off('z80', 'outF', 0x68),
    tag = off('z80', 'tag', 0xA8),
  })
end

local MEMSIZE = 512 * 1024 -- the board's RAM, and its ROM

local MOUSE_SCALE = 0.5 -- CPC mouse counts per pixel of host movement, as RVM's AMX mouse
local SIZES = { 128, 512, 1024, 2000 } -- MB, for new images (FAT16)
local UNITS = { 'master', 'slave' }

local M = device:derive(CLASS)
M.icon = 'rvm_devices_sdhc'
M.slot = 'symbiface2'
M.name = NAME

local function message(self, text)
  print('[SF2] ' .. text)
  local c = self.controller
  if c and c.message then pcall(c.message, c, { text = text }) end
end

local function sizeName(mb) return mb >= 1000 and (math.floor(mb / 1000 + 0.5) .. 'GB') or (mb .. 'MB') end

-- Insert the image saved in self[unit] ('master' / 'slave') into the board
local function insert(self, unit)
  if not self.ctx then return true end
  local i = unit == 'slave' and 1 or 0
  local path = self[unit]
  if type(path) ~= 'string' or path == '' then
    lib.sf2SetImage(self.ctx, i, nil, nil, 0)
    return true
  end
  local err = ffi.new('char[512]')
  local n = lib.sf2SetImage(self.ctx, i, path, err, 512)
  if n == 0 then
    message(self, NAME .. ' ' .. unit .. ': ' .. ffi.string(err))
    return false
  end
  if lib.sf2ReadOnly(self.ctx, i) ~= 0 then message(self, NAME .. ' ' .. unit .. ': the image is read-only') end
  return true
end

-- The RAM and ROM settings. Another RAM expansion in the machine (the 1MB expansion and the X-Mem
-- use the slot 'mem0') answers the same ports, so the board's RAM steps aside for it, and the ROM
-- slot of an M4 Board is left to the M4.
local function applyMemory(self)
  if not self.ctx then return end
  local reserved, other = 0, false
  local m4 = package.loaded['rvm.machine.amstradcpc.devices.misc.m4']
  for _, d in ipairs(self.machine and self.machine.devices or {}) do
    if d._class and d._class.slot == 'mem0' then other = true end
    if m4 and d._class == m4 then reserved = bit.bor(reserved, bit.lshift(1, bit.band(tonumber(d.romSlot) or 6, 31))) end
  end
  self.otherRam = other
  lib.sf2SetRam(self.ctx, self.ram ~= false and not other and 1 or 0)
  local visible = bit.band(self.romSwitches, 255) + (self.romJ2 ~= false and 0xFFFFFF00 or 0)
  lib.sf2RomSlots(self.ctx, visible, reserved % 0x100000000)
end

-- A ROM's name: the first string of its command name table
local function romName(self, slot)
  if not self.ctx or bit.band(lib.sf2RomUsed(self.ctx), bit.lshift(1, slot)) == 0 then return nil end
  local p = lib.sf2Rom(self.ctx) + slot * 16384
  local at = p[4] + p[5] * 256 - 0xC000
  local s = ''
  while at >= 0 and at < 16384 and #s < 16 do
    local c = p[at] % 128
    if c < 32 then break end
    s = s .. string.char(c)
    if p[at] >= 128 then break end
    at = at + 1
  end
  return #s > 0 and s or 'unnamed'
end

-- Options panel, opened from the toolbar icon like RVM's X-Mem panel: the two IDE images, new
-- images, the PS/2 mouse, the RAM and the ROMs
local Panel
do
  local okUI, err = pcall(function()
    local color = require 'h.color'
    local layer = require 'ne.view.layer'
    local label = require 'ne.view.label'
    local switch = require 'ne.view.switch'
    local view = require 'ne.view'
    local theme = require 'rvm.theme'

    Panel = layer:derive('rvm.layers.panels.device.symbiface2')

    local function text(t, x, y, size, col)
      return label:new { left = x, top = y, h = size + 4, size = size, text = t, textColor = color:new(col or '#ccc') }
    end
    local function short(p)
      if type(p) ~= 'string' or p == '' then return '(no image)' end
      if #p > 52 then return '...' .. p:sub(-49) end
      return p
    end

    function Panel.instances:init(a)
      h.combine(self, a)
      Panel.base.instances.init(self, a)
      local dev = self.device
      self.newSize = 512
      -- RVM shrinks the emulator screen into the panel's placeHolder (right side); options on the left
      self.placeHolder = view:new { left = 580, right = 10, top = 60, bottom = 10 }
      self:add(self.placeHolder)
      self.paths = {}
      for k, unit in ipairs(UNITS) do
        local y = 60 + (k - 1) * 115
        local title = text(k == 1 and 'IDE master' or 'IDE slave', 10, y, 22)
        local path = text('', 10, y + 30, 16, '#fb0')
        local open = theme:button('normal', { left = 10, top = y + 58, w = 150, h = 30, title = 'Open image...' })
        local new = theme:button('normal', { left = 170, top = y + 58, w = 150, h = 30, title = 'New image...' })
        local eject = theme:button('normal', { left = 330, top = y + 58, w = 100, h = 30, title = 'Eject' })
        open.click = function() self:open(unit) end
        new.click = function() self:new(unit) end
        eject.click = function()
          dev[unit] = nil
          insert(dev, unit)
          self:updateData()
        end
        self.paths[unit] = path
        self:add(title, path, open, new, eject)
      end

      self.sizeTitle = text('New image size (FAT16)', 10, 290, 18)
      self:add(self.sizeTitle)
      self.sizeButtons = {}
      for i, s in ipairs(SIZES) do
        local b = theme:button('normal', { left = 10 + (i - 1) * 105, top = 318, w = 95, h = 30, title = sizeName(s) })
        b.click = function()
          self.newSize = s
          self:updateData()
        end
        self.sizeButtons[i] = b
        self:add(b)
      end
      self.sizeNow = text('', 440, 324, 16, '#fb0')
      self:add(self.sizeNow)

      self.mouseTitle = text('PS/2 mouse', 10, 370, 22)
      self.mouseSwitch = switch:new { left = 10, top = 400, w = 300, h = 34, onText = 'Mouse On', offText = 'Mouse Off',
        state = dev.mouse ~= false }
      self.mouseSwitch.click = function()
        dev.mouse = dev.mouse == false
        if dev.ctx then lib.sf2MouseEnable(dev.ctx, dev.mouse and 1 or 0) end
      end
      self.ramTitle = text('512K RAM', 300, 370, 22)
      self.ramSwitch = switch:new { left = 300, top = 400, w = 260, h = 34, onText = 'RAM On', offText = 'RAM Off',
        state = dev.ram ~= false }
      self.ramSwitch.click = function()
        dev.ram = dev.ram == false
        applyMemory(dev)
        self:updateData()
      end
      self.ramNote = text('', 300, 489, 16, '#fb0')
      self:add(self.ramTitle, self.ramSwitch, self.ramNote)

      self.romSlot = 1
      self.romTitle = text('ROMs (512K, 32 slots)', 10, 510, 22)
      self.romNow = text('', 10, 540, 16, '#fb0')
      self:add(self.romTitle, self.romNow)
      local x = 10
      local function button(w, title, click)
        local b = theme:button('normal', { left = x, top = 568, w = w, h = 30, title = title })
        b.click = function()
          click()
          self:updateData()
        end
        x = x + w + 10
        self:add(b)
      end
      button(40, '<', function() self.romSlot = (self.romSlot + 31) % 32 end)
      button(40, '>', function() self.romSlot = (self.romSlot + 1) % 32 end)
      button(130, 'Load ROM...', function() self:loadRom() end)
      button(90, 'Clear', function() if dev.ctx then lib.sf2ClearRom(dev.ctx, self.romSlot) end end)
      button(130, 'Show / hide', function()
        if self.romSlot < 8 then dev.romSwitches = bit.bxor(dev.romSwitches, bit.lshift(1, self.romSlot))
        else dev.romJ2 = dev.romJ2 == false end
        applyMemory(dev)
      end)
      self.romNote = text('Reset the CPC after a change. ROMs 8-31 show and hide together.', 10, 606, 16, '#888')
      self:add(self.romNote)

      self.note = text('Capture the mouse with Alt+M in the emulator window.', 10, 445, 16, '#888')
      self.note2 = text('The real time clock runs from this PC\'s clock.', 10, 467, 16, '#888')
      self:add(self.mouseTitle, self.mouseSwitch, self.note, self.note2)
      return self
    end

    function Panel.instances:loadRom()
      local dev = self.device
      local win = self:getWindow()
      if not (dev.ctx and win and win.openPanel) then return end
      local slot = self.romSlot
      win:openPanel({ { name = 'ROM files', ext = { 'rom', 'bin' } } }, function(path)
        if type(path) ~= 'string' or path == '' then return end
        if WIN then path = path:gsub('/', '\\') end
        local err = ffi.new('char[512]')
        if lib.sf2LoadRom(dev.ctx, slot, path, err, 512) == 0 then message(dev, NAME .. ': ' .. ffi.string(err)) end
        self:updateData()
      end, function() end)
    end

    function Panel.instances:open(unit)
      local dev = self.device
      local win = self:getWindow()
      if not (win and win.openPanel) then return end
      win:openPanel({ { name = 'Hard disk images', ext = { 'img', 'hdf', 'hdd', 'ima', 'bin' } } }, function(path)
        if type(path) ~= 'string' or path == '' then return end
        if WIN then path = path:gsub('/', '\\') end
        local old = dev[unit]
        dev[unit] = path
        if not insert(dev, unit) then
          dev[unit] = old
          insert(dev, unit)
        end
        self:updateData()
      end, function() end)
    end

    function Panel.instances:new(unit)
      local dev = self.device
      local win = self:getWindow()
      if not (win and win.savePanel) then return end
      local size = self.newSize
      win:savePanel({ { name = 'Hard disk image', ext = { 'img' } } }, function(path)
        if type(path) ~= 'string' or path == '' then return end
        if WIN then path = path:gsub('/', '\\') end
        if not path:lower():match('%.[a-z]+$') then path = path .. '.img' end
        if dev.master == path or dev.slave == path then
          message(dev, NAME .. ': ' .. path .. ' is in use')
          return
        end
        local err = ffi.new('char[512]')
        if lib.sf2CreateImage(path, size, err, 512) == 0 then
          message(dev, NAME .. ': ' .. ffi.string(err))
          return
        end
        dev[unit] = path
        insert(dev, unit)
        message(dev, NAME .. ': new ' .. sizeName(size) .. ' image ' .. path)
        self:updateData()
      end, function() end)
    end

    function Panel.instances:updateData()
      local dev = self.device
      for _, unit in ipairs(UNITS) do self.paths[unit]:setText(short(dev[unit])) end
      self.sizeNow:setText(sizeName(self.newSize))
      self.mouseSwitch:setState(dev.mouse ~= false)
      self.ramSwitch:setState(dev.ram ~= false)
      self.ramNote:setText(dev.otherRam and dev.ram ~= false and 'RAM: the other expansion is used' or '')
      local n = self.romSlot
      local shown = n >= 8 and dev.romJ2 ~= false or n < 8 and bit.band(dev.romSwitches, bit.lshift(1, n)) ~= 0
      self.romNow:setText('ROM ' .. n .. ': ' .. (romName(dev, n) or '(empty)') .. (shown and ', shown' or ', hidden'))
    end
  end)
  if not okUI then
    print('[SF2] options panel unavailable: ' .. tostring(err))
    Panel = nil
  end
end

function M.instances:init(a)
  h.combine(self, a)
  M.base.instances.init(self, a)
  self.name = NAME
  if self.mouse == nil then self.mouse = true end
  if self.ram == nil then self.ram = true end
  if self.romJ2 == nil then self.romJ2 = true end
  self.romSwitches = tonumber(self.romSwitches) or 126 -- not over BASIC (0) and AMSDOS (7)
  local c = self.controller
  if Panel and c and c.addMediaButton then
    local ok, err = pcall(function()
      local color = require 'h.color'
      local icon = require 'ne.view.icon'
      local args = { align = 'none', normal = '#bbb', w = 20, size = 26, tooltip = NAME, toolx = -35,
        toolDuration = 2, h = 36, icon = 'harddisk', distance = 0.05 }
      args.over = color.papayaWhip and color.papayaWhip() or nil
      self.button = icon:new(args)
      self.panel = Panel:new { left = 0, right = 0, top = 0, bottom = 0, device = self, controller = c }
      self.button.click = function()
        local ok2, e2 = xpcall(function()
          self.panel:updateData()
          c:transition(self.panel)
        end, debug.traceback)
        if not ok2 then print('[SF2] ' .. tostring(e2)) end
      end
      c:addMediaButton(self.button, 'symbiface2', function(ctl) ctl:transition(self.panel) end)
    end)
    if not ok then print('[SF2] options button unavailable: ' .. tostring(err)) end
  end
  return self
end

function M.instances:remove()
  if self.button and self.controller and self.controller.removeMediaButton then
    pcall(self.controller.removeMediaButton, self.controller, self.button, 'symbiface2')
  end
  if self.machine and rawget(self.machine, '__sf2dev') == self then rawset(self.machine, '__sf2dev', nil) end
  if self.ctx then
    lib.sf2SetImage(self.ctx, 0, nil, nil, 0)
    lib.sf2SetImage(self.ctx, 1, nil, nil, 0)
  end
  local b = M.base.instances.remove
  if b then return b(self) end
end

-- The PS/2 mouse. RVM gives mouse events to the machine's one mouse device (the AMX mouse sets
-- itself as machine.mouseDevice). This board wraps the machine's mouse methods instead, so it gets
-- the events too, next to an AMX mouse, whatever order the devices are in.
function M.instances:sf2mouseMove(dx, dy)
  lib.sf2MouseMove(self.ctx, (tonumber(dx) or 0) * MOUSE_SCALE, (tonumber(dy) or 0) * MOUSE_SCALE)
end
function M.instances:sf2mouseDown(b) lib.sf2MouseButton(self.ctx, tonumber(b) or 0, 1) end
function M.instances:sf2mouseUp(b) lib.sf2MouseButton(self.ctx, tonumber(b) or 0, 0) end
function M.instances:sf2mouseWheel(d)
  d = tonumber(d) or 0
  -- RVM reports the wheel turned up (away from the user) as negative, as the PS/2 wheel does
  if d > 0 then lib.sf2MouseWheel(self.ctx, 1) elseif d < 0 then lib.sf2MouseWheel(self.ctx, -1) end
end

local function hookMouse(machine, dev)
  rawset(machine, '__sf2dev', dev)
  if rawget(machine, '__sf2MouseWrapped') then return end
  rawset(machine, '__sf2MouseWrapped', true)
  for _, name in ipairs { 'mouseMove', 'mouseDown', 'mouseUp', 'mouseWheel' } do
    local orig = machine[name]
    rawset(machine, name, function(m, ...)
      if type(orig) == 'function' then orig(m, ...) end
      local d = rawget(m, '__sf2dev')
      if d and d.ctx and d.mouse ~= false then
        local ok, e = pcall(d['sf2' .. name], d, ...)
        if not ok then print('[SF2] ' .. tostring(e)) end
      end
    end)
  end
  local origHas = machine.hasMouse
  rawset(machine, 'hasMouse', function(m, ...)
    local d = rawget(m, '__sf2dev')
    if d and d.ctx and d.mouse ~= false then return true end
    if type(origHas) == 'function' then return origHas(m, ...) end
    return false
  end)
end

-- A machine with the board is saved under a wrapper class (rvm.machine.amstradcpc.symbiface2.cpc6128,
-- ...). The wrapper module (lua/rvm/machine/amstradcpc/symbiface2/*.lua) loads this file (and the M4
-- Board and 1MB RAM addons, if they are installed) and returns RVM's stock class, so RVM loads the
-- addon at startup and the board is in the add-device menu. A machine file has one class, so this
-- one also takes the place of the M4's and the 1MB expansion's wrapper classes. The SmartWatch's
-- wrapper class is kept: it loads this addon as well.
local STOCK = '^rvm%.machine%.amstradcpc%.(cpc[%w%.]+)$'
local OTHERWRAP = '^rvm%.machine%.amstradcpc%.[%w_]+%.(cpc[%w%.]+)$' -- m4.cpc6128, ram1mb.cpc6128, ...
local WRAP = 'rvm.machine.amstradcpc.symbiface2.'
local KEEP = '^rvm%.machine%.amstradcpc%.smartwatch%.'

local function hasMe(machine)
  for _, d in ipairs(machine.devices or {}) do
    if d._class == M then return true end
  end
  return false
end

local function wrapSave(machine)
  if rawget(machine, '__sf2SaveWrapped') then return end
  local orig = machine.saveMachine
  if type(orig) ~= 'function' then return end
  rawset(machine, '__sf2SaveWrapped', true)
  rawset(machine, 'saveMachine', function(m, ...)
    local t = orig(m, ...)
    if type(t) == 'table' and type(t.class) == 'string' then
      -- the SmartWatch's wrapper class already loads this addon too: leave it
      local stock = not t.class:match(KEEP) and (t.class:match(STOCK) or t.class:match(OTHERWRAP))
      if stock and hasMe(m) then t.class = WRAP .. stock end
    end
    return t
  end)
end

-- Add "Expansions > SYMBiFACE II" to the CPC 464/664/6128 add-device menu
local function register()
  local ok, cpc = pcall(require, 'rvm.machine.amstradcpc.cpc464')
  if not ok or type(cpc) ~= 'table' or not cpc.instances or not cpc.instances.devicesAvailable then return end
  local ok2, list = pcall(cpc.instances.devicesAvailable, nil)
  if not ok2 or type(list) ~= 'table' then return end
  local cat
  for _, c in ipairs(list) do
    for _, d in ipairs(c.childs or {}) do
      if d.class == M then return end
    end
    if c.name == 'Expansions' then cat = c end
  end
  if not cat then
    cat = { name = 'Expansions', image = 'rvm_devices_sdhc', childs = {} }
    table.insert(list, cat)
  end
  table.insert(cat.childs, { name = NAME, class = M })
end
register()

local function hex(p, n)
  local t = {}
  for i = 0, n - 1 do t[#t + 1] = string.format('%02x', p[i]) end
  return table.concat(t)
end

function M.instances:configure(machine)
  local class = tostring(machine._className or machine.class or '')
  if class:find('plus') or class:find('gx4000') then
    message(self, NAME .. ': only the CPC 464/664/6128 are supported')
    return
  end
  self.machine = machine
  wrapSave(machine)
  local fresh = not self.ctx
  if fresh then
    local ctx = lib.sf2Create()
    if ctx == nil then
      message(self, NAME .. ': out of memory')
      return
    end
    self.ctx = ctx
    -- the clock's RAM and its offset from this PC's clock (see save below)
    if type(self.rtc) == 'string' and #self.rtc == 256 then
      local ram = lib.sf2RtcRam(ctx)
      for i = 0, 127 do ram[i] = tonumber(self.rtc:sub(i * 2 + 1, i * 2 + 2), 16) or 0 end
    end
    lib.sf2SetRtcOffset(ctx, tonumber(self.rtcOffset) or 0)
    lib.sf2MouseEnable(ctx, self.mouse ~= false and 1 or 0)
    self:loadRomData(self.roms)
    self.roms = nil
    for _, unit in ipairs(UNITS) do insert(self, unit) end
  end
  if lib.sf2Attach(self.ctx, machine.handle, offsets(class:find('cpc6128') ~= nil)) == 0 then
    message(self, NAME .. ': could not attach to the machine')
    return
  end
  hookMouse(machine, self)
  applyMemory(self)
  -- a session or state file passes the RAM in (see save below)
  if fresh and self.snapshot then
    self:loadSnapshot(self.snapshot)
    self.snapshot = nil
  end
end

-- Copy saved (compressed) bytes back into the board's memory
local function restore(z, p)
  if not z then return end
  local ok, err = pcall(function()
    local raw = z:uz()
    ffi.copy(p, raw.bytes, math.min(MEMSIZE, tonumber(raw.sz or raw.size) or 0))
  end)
  if not ok then print('[SF2] could not restore memory: ' .. tostring(err)) end
end

function M.instances:loadRomData(z)
  restore(z, lib.sf2Rom(self.ctx))
  lib.sf2RomChanged(self.ctx)
end

function M.instances:saveSnapshot()
  local b = M.base.instances.saveSnapshot
  local s = b and b(self) or {}
  if self.ctx then
    s.state = lib.sf2GetState(self.ctx)
    s.ram = data:new(lib.sf2Ram(self.ctx), MEMSIZE):z()
  end
  return s
end

function M.instances:loadSnapshot(s)
  local b = M.base.instances.loadSnapshot
  if b then pcall(b, self, s) end
  if not (self.ctx and type(s) == 'table') then return end
  restore(s.ram, lib.sf2Ram(self.ctx))
  if s.state then lib.sf2SetState(self.ctx, tonumber(s.state) or 0) end
end

function M.instances:save(withSnapshot)
  local t = M.base.instances.save(self, withSnapshot)
  t.master, t.slave = self.master, self.slave
  t.mouse = self.mouse ~= false
  t.ram = self.ram ~= false
  t.romSwitches, t.romJ2 = self.romSwitches, self.romJ2 ~= false
  if withSnapshot and self.ctx then t.snapshot = self:saveSnapshot() end
  if self.ctx then
    -- the ROMs have a battery: they are kept with the machine, whatever the session
    if lib.sf2RomUsed(self.ctx) ~= 0 then t.roms = data:new(lib.sf2Rom(self.ctx), MEMSIZE):z() end
    t.rtc = hex(lib.sf2RtcRam(self.ctx), 128)
    t.rtcOffset = math.floor(lib.sf2GetRtcOffset(self.ctx))
  else
    t.rtc, t.rtcOffset, t.roms = self.rtc, self.rtcOffset, self.roms
  end
  return t
end

return M
