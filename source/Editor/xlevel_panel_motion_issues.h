#pragma once
// Motion Issues panel: what motion matching decided, and why, for a moment the user (or an AI) marked while the game ran.
//  - Mark issue: sets the selected character's Animation/MarkIssue (the same property a command or the Inspector sets); the renderer
//    writes the last 20 s of its matching searches to <project>/Cache/Temp/AnimIssues as JSON lines (xanimation::DecisionJson).
//  - The incident on the shared timeline (xeditor_timeline.h): a row of switches, a row of every search; Previous / Next switch.
//  - The decision card for the selected search: what happened, why the rule accepted it, the largest cost differences, where to act,
//    what is not established. Facts come from the recorded fields only (the explain tool prints the same card for the AI).
//  - The paths seen from above: the achieved path (solid), the mover's look-ahead (dashed), the matcher's query (dotted) - told apart
//    by line style and markers, not colour alone.
#include "source/Tools/Editor/xeditor_timeline.h"
#include "imgui.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <functional>
#include <set>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace xlevel::motion_issues
{
    namespace tl = xeditor::timeline;

    // One recorded search, the fields the panel shows
    struct record
    {
        double m_T = 0; int m_Verdict = 0; bool m_bEnding = false, m_bBandFallback = false;
        int m_NowClip = -1, m_BestClip = -1; double m_NowTime = 0, m_BestTime = 0, m_Cost = 0, m_NowCost = 0, m_Bar = 0;
        double m_BestSplit[6] = {}, m_NowSplit[6] = {}, m_WishPos[9] = {}, m_Pos[3] = {}, m_Pred[8] = {}, m_PredErr = 0, m_YawDeg = 0;
        bool m_bHasPos = false, m_bHasPred = false;
        bool Jumped() const noexcept { return m_Verdict == 4; }
    };

    // The numbers after "key": (one number or an array)
    inline std::vector<double> Field(const std::string& L, const char* pKey)
    {
        std::vector<double> V; const auto K = std::format("\"{}\":", pKey); auto i = L.find(K);
        if (i == std::string::npos) return V;
        i += K.size(); const bool bArr = L[i] == '[';
        const char* p = L.c_str() + i + (bArr ? 1 : 0);
        for (;;) { char* e; const double d = std::strtod(p, &e); if (e == p) break; V.push_back(d); p = e; if (!bArr || *p != ',') break; ++p; }
        return V;
    }
    inline std::vector<record> Load(const std::filesystem::path& P)
    {
        std::vector<record> Out; std::ifstream F(P); std::string L;
        const auto Copy = [](const std::vector<double>& V, double* pOut, std::size_t n) { for (std::size_t k = 0; k < std::min(n, V.size()); ++k) pOut[k] = V[k]; return V.size() >= n; };
        while (std::getline(F, L))
        {
            if (L.empty() || L[0] != '{') continue;
            record R; const auto One = [&](const char* k, double d = 0) { const auto V = Field(L, k); return V.empty() ? d : V[0]; };
            R.m_T = One("t"); R.m_Verdict = int(One("verdict")); R.m_bEnding = One("ending") != 0; R.m_bBandFallback = One("band_fallback") != 0;
            R.m_NowClip = int(One("now_clip", -1)); R.m_BestClip = int(One("best_clip", -1)); R.m_NowTime = One("now_time"); R.m_BestTime = One("best_time");
            R.m_Cost = One("cost"); R.m_NowCost = One("nowcost"); R.m_Bar = One("bar");
            Copy(Field(L, "best_split"), R.m_BestSplit, 6); Copy(Field(L, "now_split"), R.m_NowSplit, 6); Copy(Field(L, "wish_pos"), R.m_WishPos, 9);
            R.m_bHasPos = Copy(Field(L, "pos"), R.m_Pos, 3); R.m_bHasPred = Copy(Field(L, "pred"), R.m_Pred, 8);
            R.m_PredErr = One("pred_err10"); R.m_YawDeg = One("yaw_deg");
            Out.push_back(R);
        }
        return Out;
    }

    inline constexpr const char* group_names_v[6] = { "feet position", "feet velocity", "hips velocity", "trajectory position", "trajectory direction", "warp stretch" };
    inline constexpr const char* where_v[6] = { "the pose channels (the clips' foot placement)", "the pose channels (foot speed)", "the pose channels (hips speed)",
        "the prediction source (where the query says it goes) or the clips' travel coverage", "the prediction source's facing or the clips' turn coverage", "speed coverage: no clip at the asked speed" };
    inline const char* VerdictText(int v) noexcept { switch (v) { case 1: return "kept (same)"; case 2: return "kept (too soon after the last switch)"; case 3: return "kept (the challenger did not beat the bar)"; case 4: return "SWITCHED"; default: return "no search"; } }

    // The decision card: the same reading as the explain tool's, from recorded fields only
    inline std::vector<std::string> Card(const record& D)
    {
        std::vector<std::string> C;
        C.push_back(std::format("{:.2f} s  {}: clip {} at {:.2f} s -> clip {} at {:.2f} s", D.m_T, VerdictText(D.m_Verdict), D.m_NowClip, D.m_NowTime, D.m_BestClip, D.m_BestTime));
        const char* pBand = D.m_bBandFallback ? " No gait was in the speed band: the pick ignored the band." : "";
        if (D.m_bEnding)              C.push_back(std::format("What: the playing one-shot was running out (a forced search); continuing was no candidate.{}", pBand));
        else if (D.m_NowCost >= 1e30) C.push_back(std::format("What: the playing motion could NOT continue: it was excluded (out of the speed band); the challenger cost {:.2f}.{}", D.m_Cost, pBand));
        else                          C.push_back(std::format("What: the playing motion could continue (cost {:.2f}); the challenger cost {:.2f}.{}", D.m_NowCost, D.m_Cost, pBand));
        if (D.Jumped() && !D.m_bEnding && D.m_NowCost >= 1e30) C.push_back("Why: carrying on had no cost (excluded), so there was no bar to beat.");
        else if (D.Jumped() && !D.m_bEnding)                    C.push_back(std::format("Why: the challenger beat the switch bar {:.2f} (carrying on minus clip change, margin and 10 %) by {:.2f}.", D.m_Bar, D.m_Bar - D.m_Cost));
        else if (!D.Jumped())                                   C.push_back(std::format("Why: {}; bar {:.2f}, challenger {:.2f}.", VerdictText(D.m_Verdict), D.m_Bar, D.m_Cost));
        int Order[6] = { 0, 1, 2, 3, 4, 5 }; double Diff[6];
        for (int i = 0; i < 6; ++i) Diff[i] = D.m_BestSplit[i] - D.m_NowSplit[i];
        std::sort(Order, Order + 6, [&](int a, int b) { return Diff[a] < Diff[b]; });
        if (!D.m_bEnding)
        {
            std::string G, P;
            for (int k = 0, n = 0; k < 6 && n < 3; ++k) if (Diff[Order[k]] < -0.01) { G += std::format("{}{} {:+.2f}", n++ ? ", " : "", group_names_v[Order[k]], Diff[Order[k]]); }
            for (int k = 5, n = 0; k >= 0 && n < 2; --k) if (Diff[Order[k]] > 0.01) { P += std::format("{}{} {:+.2f}", n++ ? ", " : "", group_names_v[Order[k]], Diff[Order[k]]); }
            C.push_back(std::format("Largest differences (challenger - continuing): {}; it pays more in: {}.", G.empty() ? "none" : G, P.empty() ? "nothing" : P));
        }
        int Top = Order[0];
        if (D.m_bEnding || Diff[Order[0]] >= -0.01) Top = int(std::max_element(D.m_BestSplit, D.m_BestSplit + 6) - D.m_BestSplit);
        if (D.m_bHasPos && D.m_bHasPred)
        {
            const double W = std::hypot(D.m_WishPos[6], D.m_WishPos[8]), M = std::hypot(D.m_Pred[6] - D.m_Pos[0], D.m_Pred[7] - D.m_Pos[2]);
            C.push_back(std::format("Wish vs the mover (1.0 s ahead): the matcher asked {:.2f} m, the mover's look-ahead says {:.2f} m (gap {:+.2f} m; its own last error {:.2f} m).", W, M, M - W, D.m_PredErr));
        }
        C.push_back(std::format("Where to act: {}.", where_v[Top]));
        C.push_back("Not established: whether this switch is visible or harmful in motion (a lane rerun says), nor that another source would avoid it (a query comparison says).");
        return C;
    }

    inline constexpr tl::tick tps_v = tl::animation_ticks_per_second_v;
    enum : std::uint64_t { row_switches = 1, row_searches = 2 };

    struct panel;
    struct doc final : tl::document
    {
        panel& m_P; explicit doc(panel& P) noexcept : m_P(P) {}
        void          Rows(std::vector<tl::row_desc>& Out) override;
        void          PlaybackRange(tl::tick& A, tl::tick& B) override;
        std::string   SetPlaybackRange(tl::tick, tl::tick) override { return "the incident's range is what was recorded"; }
        std::uint64_t Revision() override;
        std::string   Commit(const tl::plan&) override { return "an incident is a record: nothing to edit"; }
        void          OnSelection(const std::set<tl::item_ref>& S) override;
        void          Seek(tl::tick T) override;
    };
    struct rows final : tl::row_type
    {
        panel& m_P; explicit rows(panel& P) noexcept : m_P(P) {}
        void Query(const tl::row_desc& R, const tl::query& Q, std::vector<tl::item>& Out) override;
    };

    struct panel
    {
        std::vector<std::filesystem::path> m_Files;
        std::filesystem::path               m_Open;
        std::vector<record>                 m_Recs;
        int                                 m_iSel = -1;
        std::uint64_t                       m_Revision = 1;
        double                              m_ListAge = 1e9;
        tl::state                           m_TL;
        tl::transport                       m_Tr;
        doc                                 m_Doc{ *this };
        rows                                m_Rows{ *this };
        tl::registry                        m_Types{ { row_switches, &m_Rows }, { row_searches, &m_Rows } };

        tl::tick Tick(double t) const noexcept { return tl::tick(std::llround((t - (m_Recs.empty() ? 0 : m_Recs.front().m_T)) * double(tps_v))); }
        void Select(int i) noexcept { if (i < 0 || i >= int(m_Recs.size())) return; m_iSel = i; m_Tr.m_Time = Tick(m_Recs[std::size_t(i)].m_T); }
        int  At(tl::tick T) const noexcept { int Best = -1; for (int i = 0; i < int(m_Recs.size()); ++i) if (Tick(m_Recs[std::size_t(i)].m_T) <= T) Best = i; return Best < 0 && !m_Recs.empty() ? 0 : Best; }
        int  Switch(int From, int Dir) const noexcept { for (int i = From + Dir; i >= 0 && i < int(m_Recs.size()); i += Dir) if (m_Recs[std::size_t(i)].Jumped()) return i; return From; }
        void Open(const std::filesystem::path& P)
        {
            m_Open = P; m_Recs = Load(P); ++m_Revision; m_TL = {}; m_iSel = -1;
            for (int i = int(m_Recs.size()) - 1; i >= 0; --i) if (m_Recs[std::size_t(i)].Jumped()) { Select(i); break; }     // (opens at the last switch before the mark)
            if (m_iSel < 0 && !m_Recs.empty()) Select(int(m_Recs.size()) - 1);
        }
        void Refresh(const std::filesystem::path& Dir)
        {
            m_Files.clear(); std::error_code E;
            for (auto It = std::filesystem::directory_iterator(Dir, E); !E && It != std::filesystem::directory_iterator(); It.increment(E))
                if (It->path().extension() == ".jsonl") m_Files.push_back(It->path());
            std::sort(m_Files.begin(), m_Files.end(), [](const auto& a, const auto& b) { std::error_code e1, e2; return std::filesystem::last_write_time(a, e1) > std::filesystem::last_write_time(b, e2); });
            if (!m_Files.empty() && m_Files.front() != m_Newest) { const bool bFirst = m_Newest.empty(); m_Newest = m_Files.front(); if (!bFirst || m_Open.empty()) { Open(m_Newest); m_bFocus = true; } }     // (a new mark opens itself)
        }
        std::filesystem::path               m_Newest;
        bool                                m_bFocus = false;     // (bring the tab forward: a new incident arrived)

        // the three paths from above, around the selected search
        void DrawPaths(ImVec2 Size)
        {
            ImDrawList& D = *ImGui::GetWindowDrawList(); const ImVec2 O = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("paths", Size);
            D.AddRectFilled(O, ImVec2(O.x + Size.x, O.y + Size.y), IM_COL32(24, 26, 30, 255));
            if (m_iSel < 0 || !m_Recs[std::size_t(m_iSel)].m_bHasPos) { D.AddText(ImVec2(O.x + 8, O.y + 8), IM_COL32(160, 160, 160, 255), "No positions in this record (a bench file)"); return; }
            const auto& S = m_Recs[std::size_t(m_iSel)];
            const float Scale = std::min(Size.x, Size.y) / 6.0f;      // 6 m across
            const ImVec2 C(O.x + Size.x * 0.5f, O.y + Size.y * 0.5f);
            const auto Px = [&](double x, double z) { return ImVec2(C.x + float(x - S.m_Pos[0]) * Scale, C.y - float(z - S.m_Pos[2]) * Scale); };
            for (int g = -3; g <= 3; ++g) { D.AddLine(ImVec2(C.x + g * Scale, O.y), ImVec2(C.x + g * Scale, O.y + Size.y), IM_COL32(40, 44, 50, 255)); D.AddLine(ImVec2(O.x, C.y + g * Scale), ImVec2(O.x + Size.x, C.y + g * Scale), IM_COL32(40, 44, 50, 255)); }
            const ImU32 Ach = IM_COL32(230, 230, 230, 255), Mov = IM_COL32(110, 190, 255, 255), Qry = IM_COL32(255, 190, 90, 255);
            // achieved: solid, the whole recording (the selected search's place ringed)
            for (std::size_t i = 1; i < m_Recs.size(); ++i) if (m_Recs[i].m_bHasPos && m_Recs[i - 1].m_bHasPos) D.AddLine(Px(m_Recs[i - 1].m_Pos[0], m_Recs[i - 1].m_Pos[2]), Px(m_Recs[i].m_Pos[0], m_Recs[i].m_Pos[2]), Ach, 2.0f);
            for (const auto& R : m_Recs) if (R.Jumped() && R.m_bHasPos) D.AddCircle(Px(R.m_Pos[0], R.m_Pos[2]), 4.0f, IM_COL32(255, 90, 90, 255), 0, 1.5f);
            D.AddCircleFilled(C, 5.0f, Ach);
            // mover's look-ahead: dashed, circles at 0.2 / 0.4 / 0.6 / 1.0 s
            if (S.m_bHasPred)
            {
                ImVec2 A = C;
                for (int k = 0; k < 4; ++k)
                {
                    const ImVec2 B = Px(S.m_Pred[2 * k], S.m_Pred[2 * k + 1]);
                    for (int d = 0; d < 8; d += 2) D.AddLine(ImVec2(A.x + (B.x - A.x) * d / 8.0f, A.y + (B.y - A.y) * d / 8.0f), ImVec2(A.x + (B.x - A.x) * (d + 1) / 8.0f, A.y + (B.y - A.y) * (d + 1) / 8.0f), Mov, 2.0f);
                    D.AddCircle(B, 4.0f, Mov, 0, 2.0f); A = B;
                }
            }
            // matcher's query: dotted, squares at 0.33 / 0.66 / 1.0 s (character frame turned by the recorded heading)
            {
                const double y = S.m_YawDeg * 0.0174532925, c = std::cos(y), s = std::sin(y); ImVec2 A = C;
                for (int k = 0; k < 3; ++k)
                {
                    const double lx = S.m_WishPos[3 * k], lz = S.m_WishPos[3 * k + 2];
                    const ImVec2 B = Px(S.m_Pos[0] + lx * c + lz * s, S.m_Pos[2] - lx * s + lz * c);
                    for (int d = 0; d < 12; d += 3) D.AddCircleFilled(ImVec2(A.x + (B.x - A.x) * d / 12.0f, A.y + (B.y - A.y) * d / 12.0f), 1.5f, Qry);
                    D.AddRect(ImVec2(B.x - 4, B.y - 4), ImVec2(B.x + 4, B.y + 4), Qry, 0, 0, 2.0f); A = B;
                }
            }
            const float Ly = O.y + 6;
            D.AddText(ImVec2(O.x + 8, Ly), Ach, "--- Achieved path   (o switch)");
            D.AddText(ImVec2(O.x + 8, Ly + 16), Mov, "- - Mover prediction (circles: 0.2/0.4/0.6/1.0 s)");
            D.AddText(ImVec2(O.x + 8, Ly + 32), Qry, ". . Matcher query (squares: 0.33/0.66/1.0 s)");
            D.AddText(ImVec2(O.x + 8, O.y + Size.y - 18), IM_COL32(140, 140, 140, 255), "From above, 1 m grid, centred on the selected search");
        }

        void Render(const std::filesystem::path& Project, const std::string& MarkCommand, bool bPlaying, const std::function<void(std::string)>& Run)
        {
            const auto Dir = Project / "Cache" / "Temp" / "AnimIssues";
            m_ListAge += ImGui::GetIO().DeltaTime;
            if (m_ListAge > 1.0) { Refresh(Dir); m_ListAge = 0; }
            if (m_bFocus) { ImGui::SetWindowFocus(); m_bFocus = false; }
            ImGui::BeginDisabled(!bPlaying || MarkCommand.empty());
            if (ImGui::Button("Mark issue")) Run(MarkCommand);
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("While the game runs: keep the selected character's last 20 s of motion-matching decisions (its Animation/MarkIssue). Select the character first.");
            ImGui::SameLine();
            const std::string Cur = m_Open.empty() ? std::string("(choose an incident)") : m_Open.filename().string();
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##incident", Cur.c_str()))
            {
                for (const auto& F : m_Files) if (ImGui::Selectable(F.filename().string().c_str(), F == m_Open)) Open(F);
                if (m_Files.empty()) ImGui::TextDisabled("None yet: Play, select a character, Mark issue");
                ImGui::EndCombo();
            }
            if (m_Recs.empty()) { ImGui::TextDisabled("No incident open."); return; }
            const int nSw = int(std::count_if(m_Recs.begin(), m_Recs.end(), [](const record& R) { return R.Jumped(); }));
            if (ImGui::Button("< Previous switch")) Select(Switch(m_iSel, -1));
            ImGui::SameLine(); if (ImGui::Button("Next switch >")) Select(Switch(m_iSel, +1));
            ImGui::SameLine(); ImGui::TextDisabled("%d searches over %.1f s, %d switches", int(m_Recs.size()), m_Recs.back().m_T - m_Recs.front().m_T, nSw);
            m_TL.m_HeaderWidth = std::min(160.0f, ImGui::GetContentRegionAvail().x * 0.3f); (void)tl::Draw(m_TL, m_Tr, m_Doc, m_Types, ImVec2(0, 3 * 26.0f + 34));
            if (const int i = At(m_Tr.m_Time); i != m_iSel && i >= 0) m_iSel = i;
            if (m_iSel < 0) return;
            const float W = ImGui::GetContentRegionAvail().x, H = ImGui::GetContentRegionAvail().y; const bool bWide = W > 640;
            if (ImGui::BeginChild("card", bWide ? ImVec2(W * 0.55f, H) : ImVec2(W, H * 0.5f), ImGuiChildFlags_Borders))
            {
                const auto C = Card(m_Recs[std::size_t(m_iSel)]);
                ImGui::TextUnformatted(C[0].c_str()); ImGui::Separator();
                for (std::size_t k = 1; k < C.size(); ++k) ImGui::TextWrapped("%s", C[k].c_str());
                if (ImGui::TreeNode("Inspect decision"))
                {
                    const auto& R = m_Recs[std::size_t(m_iSel)];
                    if (ImGui::BeginTable("split", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
                    {
                        ImGui::TableSetupColumn("cost group"); ImGui::TableSetupColumn("continuing"); ImGui::TableSetupColumn("challenger"); ImGui::TableSetupColumn("difference"); ImGui::TableHeadersRow();
                        for (int g = 0; g < 6; ++g) { ImGui::TableNextRow(); ImGui::TableNextColumn(); ImGui::TextUnformatted(group_names_v[g]); ImGui::TableNextColumn(); ImGui::Text("%.3f", R.m_NowSplit[g]); ImGui::TableNextColumn(); ImGui::Text("%.3f", R.m_BestSplit[g]); ImGui::TableNextColumn(); ImGui::Text("%+.3f", R.m_BestSplit[g] - R.m_NowSplit[g]); }
                        ImGui::EndTable();
                    }
                    ImGui::Text("Bar %.3f, challenger %.3f, continuing %s", R.m_Bar, R.m_Cost, R.m_NowCost >= 1e30 ? "excluded" : std::format("{:.3f}", R.m_NowCost).c_str());
                    ImGui::TextDisabled("File: %s", m_Open.string().c_str());
                    ImGui::TreePop();
                }
            }
            ImGui::EndChild();
            if (bWide) ImGui::SameLine();     // (narrow, as a tab beside the Inspector: the card above the paths)
            if (ImGui::BeginChild("paths_box", ImVec2(0, bWide ? H : 0))) DrawPaths(ImGui::GetContentRegionAvail());
            ImGui::EndChild();
        }
    };

    inline void doc::Rows(std::vector<tl::row_desc>& Out)
    {
        tl::row_desc A; A.m_Id = row_switches; A.m_Type = row_switches; A.m_Name = "Switches"; A.m_bToggles = false; A.m_Color = IM_COL32(220, 90, 90, 255); Out.push_back(A);
        tl::row_desc B; B.m_Id = row_searches; B.m_Type = row_searches; B.m_Name = "Searches (kept)"; B.m_bToggles = false; B.m_Color = IM_COL32(110, 120, 140, 255); Out.push_back(B);
    }
    inline void doc::PlaybackRange(tl::tick& A, tl::tick& B) { A = 0; B = m_P.m_Recs.empty() ? tps_v : m_P.Tick(m_P.m_Recs.back().m_T); }
    inline std::uint64_t doc::Revision() { return m_P.m_Revision; }
    inline void doc::OnSelection(const std::set<tl::item_ref>& S) { if (!S.empty()) m_P.Select(int(S.begin()->m_Item) - 1); }
    inline void doc::Seek(tl::tick T) { m_P.m_iSel = m_P.At(T); }
    inline void rows::Query(const tl::row_desc& R, const tl::query& Q, std::vector<tl::item>& Out)
    {
        for (int i = 0; i < int(m_P.m_Recs.size()); ++i)
        {
            const auto& D = m_P.m_Recs[std::size_t(i)];
            if ((R.m_Id == row_switches) != D.Jumped()) continue;
            const tl::tick T = m_P.Tick(D.m_T);
            if (T < Q.m_T0 || T > Q.m_T1) continue;
            tl::item I; I.m_Ref = { R.m_Id, std::uint64_t(i + 1) }; I.m_Kind = tl::item_kind::key; I.m_Seg = { T, T };
            if (D.Jumped()) I.m_Label = std::format("{} -> {}{}", D.m_NowClip, D.m_BestClip, D.m_bEnding ? " (end)" : "");
            Out.push_back(std::move(I));
        }
    }
}
