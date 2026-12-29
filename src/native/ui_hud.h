// Touch mode: quest messages not cut off on wide screens, a larger minimap and status HUD. The game defines its HUD as Lua tables (gui_defs_hud_v2); the host hands
// it this script in place of that file, and the script runs the game's own one and then scales the corner panels.
#pragma once
#include <cstdio>
#include <string>

namespace native {

// The name under which the script reaches the game's own file.
inline constexpr char kHudBase[] = "witcherre_hud_base.luc";

inline std::string HudScript(float scale) {
    // the minimap alone is larger still: 1.9 at the default 1.4, and 1 when the HUD is not scaled
    char k[64];
    std::snprintf(k, sizeof(k), "local k, m = %d / 100, %d / 100\n", int(scale * 100 + 0.5f), int(100 + (scale - 1) * 225 + 0.5f));
    return std::string("dofile(\"Scripts/") + kHudBase + "\")\n" + k + R"lua(
-- the quest and event messages are drawn through a viewport 960 units wide (a 1280x1024 design) that starts at the left
-- edge, so on a wide screen a centred line is cut just right of the middle: make it as wide as the screen
local info = CGuiNewInfoPanel
local resize, setup = info.RepositionAndResize, info.SetUpViewport
info.RepositionAndResize = function(self, x, y, z, w, h)
  return resize(self, x, y, z, math.max(w, g_pGuiMan:GetGuiWidth() / 100), h)
end
info.SetUpViewport = function(self)
  setup(self)
  self:ResizeToAspect()
end
if k <= 1 then return end  -- hud_scale 1 or less: the game's own HUD
-- the panels of the screen's right side were laid out round the original ring of the minimap: the grown one would cover
-- money, bag and tabs, so it goes while any panel is open
local options = CGuiNewOptionsPanel
local selected = options.PanelSelected
options.PanelSelected = function(self, name, opened)
  selected(self, name, opened)
  self.witcherre_open = self.witcherre_open or {}  -- not IsAnyPanelOpen(): it fails for panels without a check
  self.witcherre_open[name] = opened or nil
  self.lm_pBack:SetVisible(next(self.witcherre_open) == nil)
end
local seen = setmetatable({}, { __mode = "k" })
-- x and y of every vector under a Position, Size or HotSpot; tables shared between controls are scaled once
local function mul(v)
  if seen[v] then return end
  seen[v] = true
  if type(v) == "userdata" then v.x, v.y = v.x * k, v.y * k
  elseif type(v) == "table" then
    if v.X then v.X, v.Y = v.X * k, v.Y * k
    else for _, x in pairs(v) do if type(x) == "userdata" or type(x) == "table" then mul(x) end end end
  end
end
local function panel(name, anchored)
  local d = g_aGuiDefinitions[name]
  if anchored then mul(d.Position) end
  for id, c in pairs(d.Controls) do
    if id ~= "MedallionModel" then
      if c.Position then mul(c.Position) end
      if c.Size then mul(c.Size) end
      if c.HotSpot then mul(c.HotSpot) end
    end
  end
end
panel("StatusPanel")        -- hangs from the top left corner
-- the 3D medallion is placed in screen units from the bottom: keep its distance from the top (1192); the model
-- inside does not follow the viewport's size
local mm = g_aGuiDefinitions.StatusPanel.Controls.MedallionModel
local p, s = mm.Position, mm.Size
if p.X then p.X, p.Y, s.X, s.Y = p.X * k, 1192 - (1192 - p.Y) * k, s.X * k, s.Y * k
else p.x, p.y, s.x, s.y = p.x * k, 1192 - (1192 - p.y) * k, s.x * k, s.y * k end
local w = mm.Viewport.Models.Medallion
local q = w.Position
if q.X then q.X, q.Z = q.X * k, q.Z * k else q.x, q.z = q.x * k, q.z * k end
w.Scale = math.min(w.Scale * k, 3.3)  -- above that the wolf swallows the light of its viewport and turns black
-- the minimap, its ring and sun and moon are at m; the rim buttons move out with the ring but stay at k's size
local hud = k
k = m
panel("MinimapPanel", true) -- its own position is the offset from the top right corner
k = hud
-- the buttons on the minimap's rim: their panel sits 65 units outside the top right corner
for id, c in pairs(g_aGuiDefinitions.OptionsPanel.Controls) do
  local function rim(v)
    if type(v) == "table" and v.OrientTopRight then v = v.OrientTopRight end
    if not v or seen[v] then return end
    seen[v] = true
    if v.X then v.X, v.Y = 65 + (v.X - 65) * m, 65 + (v.Y - 65) * m
    else v.x, v.y = 65 + (v.x - 65) * m, 65 + (v.y - 65) * m end
  end
  rim(c.Position)
  k = id == "Background" and m or hud
  if c.Size then mul(c.Size) end
  if c.HotSpot then rim(c.HotSpot.Position) mul(c.HotSpot.Size) end
end
k = hud
-- the full-screen panels set their close button and icon into the minimap's frame: these grow with it
for _, d in pairs(g_aGuiDefinitions) do
  for id, c in pairs(type(d) == "table" and d.Controls or {}) do
    if (id == "Close" or id == "CloseButton" or id == "PanelIcon") and c.Position and c.Position.OrientTopRight then
      mul(c.Position) mul(c.Size)
      if c.HotSpot then mul(c.HotSpot) end
    end
  end
end
-- the diary's two rows of tabs would end under the grown frame
for _, id in ipairs{"Tabs", "Tabs2"} do
  local v = g_aGuiDefinitions.DiaryPanel.Controls[id].Position
  if v.X then v.X = v.X + 210 * (k - 1) else v.x = v.x + 210 * (k - 1) end  -- X counts from the right
end
-- and their titles, and the inventory's quest bag caption, move left of it (X counts from the right)
local function left(panel, id, by)
  local v = g_aGuiDefinitions[panel].Controls[id].Position.OrientTopRight
  if v.X then v.X = v.X + by * (k - 1) else v.x = v.x + by * (k - 1) end
end
for _, name in ipairs{"HeroPanel", "InventoryPanelBackground"} do left(name, "Label", 150) end
left("InventoryPanelRepository", "QuestLabel", 250)
-- panels of the left edge, 960 units high from the bottom: each control's corner through f, its sizes by k
local function move(name, f)
  local function corner(v)
    if not v or seen[v] then return end
    seen[v] = true
    if v.X then v.X, v.Y = f(v.X, v.Y) else v.x, v.y = f(v.x, v.y) end
  end
  for _, c in pairs(g_aGuiDefinitions[name].Controls) do
    corner(c.Position)
    if c.Size then mul(c.Size) end
    if c.HotSpot then corner(c.HotSpot.Position) mul(c.HotSpot.Size) end
  end
end
-- the weapon buttons are placed by the game's list code at their own size, and the style buttons follow them: move their
-- panel, so that they hang under the grown medallion as before
local lmb = g_aGuiDefinitions.GameplayScalableLMBPanel.Position
lmb = lmb.StretchVertical or lmb
if lmb.X then lmb.X, lmb.Y = 55 * (k - 1), -280 * (k - 1) else lmb.x, lmb.y = 55 * (k - 1), -280 * (k - 1) end
-- quick slots: about the middle one, and right of the longer weapon column
move("GameplayScalableQuickSlotPanel", function(x, y) return x * k + 96, 440 + (y - 440) * k end)
-- potion effects sit in an arc round the medallion, at places the panel's code computes
local effect = CGuiNewStatusPanel.GetEffectPosition
CGuiNewStatusPanel.GetEffectPosition = function(self, i)
  local r = effect(self, i)
  mul(r)
  return r
end
-- the sun and moon go round an arc that a function of the game computes
local sun = g_GuiLayoutManager.m_asControlPositions["Sun&Moon"]
local arc = sun.Function
sun.Function = function(t) local r = arc(t) r.x, r.y = r.x * m, r.y * m return r end
)lua";
}

}  // namespace native
