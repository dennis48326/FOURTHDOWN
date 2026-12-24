// A line of text over the game's picture (netplay.inc netplay_text): who we are waiting for, how an online match ended. Drawn
// into the window after the game's picture and before Present, on the thread that draws (gfx_d3d11.c gfx_present).
#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <cstdlib>
#include <string>

extern "C" int netplay_text(char* head, char* line, int room);

extern "C" void net_overlay(ID3D11Device* dev, ID3D11DeviceContext* ctx, int w, int h) {
  static ImGuiContext* own = nullptr;
  static ImFont *big = nullptr, *small_ = nullptr;
  static int made = 0;
  char head[256], line[256];
  if (h < 100 || !netplay_text(head, line, sizeof head)) return;
  if (!own) {
    own = ImGui::CreateContext();
    ImGui::SetCurrentContext(own);
    ImGui::GetIO().IniFilename = nullptr;
    ImGui_ImplDX11_Init(dev, ctx);
  }
  ImGui::SetCurrentContext(own);
  ImGuiIO& io = ImGui::GetIO();
  if (made != h) {  // the letters for this window's height
    made = h;
    ImGui_ImplDX11_InvalidateDeviceObjects();
    io.Fonts->Clear();
    const char* windir = std::getenv("WINDIR");
    const std::string fonts = std::string(windir ? windir : "C:\\Windows") + "\\Fonts\\";
    auto add = [&](const char* file, float size) {
      const std::string p = fonts + file;
      ImFont* f = GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES ? io.Fonts->AddFontFromFileTTF(p.c_str(), size) : nullptr;
      if (f) return f;
      ImFontConfig d;
      d.SizePixels = size;
      return io.Fonts->AddFontDefault(&d);
    };
    big = add("segoeuib.ttf", std::max(14.0f, h * 0.036f));
    small_ = add("segoeui.ttf", std::max(12.0f, h * 0.026f));
  }
  io.DisplaySize = ImVec2(float(w), float(h));
  io.DeltaTime = 1.0f / 60;
  ImGui_ImplDX11_NewFrame();
  ImGui::NewFrame();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float pad = h * 0.02f, wrap = w * 0.8f;
  const ImVec2 a = big->CalcTextSizeA(big->FontSize, FLT_MAX, wrap, head);
  const ImVec2 b = line[0] ? small_->CalcTextSizeA(small_->FontSize, FLT_MAX, wrap, line) : ImVec2(0, 0);
  const float bw = std::max(a.x, b.x) + 2 * pad, bh = a.y + b.y + 1.6f * pad, x = (w - bw) / 2, y = h * 0.06f;
  dl->AddRectFilled(ImVec2(x, y), ImVec2(x + bw, y + bh), IM_COL32(11, 12, 16, 225), h * 0.006f);
  dl->AddRectFilled(ImVec2(x, y), ImVec2(x + bw, y + h * 0.005f), IM_COL32(204, 16, 26, 255));
  dl->AddText(big, big->FontSize, ImVec2(x + (bw - a.x) / 2, y + pad * 0.8f), IM_COL32(244, 244, 246, 255), head, nullptr, wrap);
  if (line[0]) dl->AddText(small_, small_->FontSize, ImVec2(x + (bw - b.x) / 2, y + pad * 0.8f + a.y), IM_COL32(190, 194, 204, 255), line, nullptr, wrap);
  ImGui::Render();
  ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());  // (puts the device's state back)
}
