#ifndef XLEVEL_SESSION_H
#define XLEVEL_SESSION_H
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "source/Tools/Editor/xeditor_bone_field.h"
#include "dependencies/xeditor/include/xeditor/popup.h"

// The Level editor as a real xeditor::resource_editor: the ECS world, Game.dll scripting, Play/Pause/Stop,
// the Level Tree / Entity Properties / System Registry panels and their dockspace - everything
// source/Editors/LevelEditor/LevelEditor_App.h used to own directly for the one "Level" tool. The shell now
// opens this exactly like it opens Texture: xeditor::open_resource_editors::Open(LevelTypeGuid, LibraryGuid).
//
// Level does not fit xeditor::document_editor<T_DOC> - a Level is not one file with a fixed guid for life; it is
// a container whose own document guid tracks WHICHEVER level is currently loaded (xlevel::LevelDocument::
// getGuid() already reads State.m_CurrentLevel, empty until something is opened) and its "save" persists a
// whole tree of Scenes, not one descriptor. So this implements xeditor::resource_editor directly, the same
// carve-out xeditor_resource_editor.h's own top comment documents for exactly this shape.
//
// One of these per open Level, exactly like Texture: open_resource_editors::Open(LevelGuid, LibraryGuid) creates it
// (a double-click in the Assets panel, a drop, the OpenLevel command), it loads that Level, and closing the Level
// closes it. Several can be open at once; each has its own world, undo stack, panels and window ids (m_Names). What
// they share is the game module (Game.dll - the scripts belong to no Level), see level_services. One extra,
// never-shown editor without a Level exists so the commands that name no Level have something to act on when none is
// open.
//
// The command/undo split (stage (c) - a fresh, framework-owned workspace xundo::system in the shell vs. this
// session's own, entity/scene-mutation-only one) is NOT done here: m_Undo below is a fresh xundo::system with no
// commands registered against it yet - LevelEditor_CommandSet.h's command_set still lives in the shell,
// constructed against this session's m_CmdContext/m_Undo exactly as it used to be constructed against
// LevelHostSession's. Wiring the ~40 Level-tagged commands onto m_Undo directly (removing the shell's
// dependency on command_set for them) is the explicit stage (c) TODO marked below.
// xscene_editor.h first - xlevel_context.h's level_context derives from xscene::scene_context, exactly the
// same order the shell's own LevelEditor_Kit.h already requires (xscene before xlevel).
#include "plugins/xscene.plugin/source/Editor/xscene_editor.h"
#include "dependencies/xeditor/include/xeditor/hint.h"
#include "dependencies/xLIONCore/src/game/xlioncore_game.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_editor.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_editor_tabs.h"
#include "plugins/xlevel.plugin/source/Editor/game_module/LevelEditor_GamePlugin.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_scene_sanity_scan.h"
#include "dependencies/xLIONRender/src/xlionrender_env.h"
#include "source/Tools/Editor/xeditor_resource_editor.h"
#include "source/Tools/Editor/xeditor_resource_updates.h"
#include "plugins/xrender_graph.plugin/source/Module/xrender_graph_descriptor.h"     // (PostEdit on a Level whose Environment names a RenderGraph: the edit goes into the resource)
#include "source/Tools/Editor/xeditor_inspector.h"
#include "source/Tools/Editor/xeditor_toolbar.h"
#include "source/Tools/Editor/xeditor_camera_toolbar.h"
#include "source/Tools/Editor/xeditor_mesh_budget.h"
#include "dependencies/xeditor/include/xeditor/host.h"
#include "dependencies/toolbar.imgui/ximgui_toolbar.h"
#include "dependencies/actions.imgui/ximgui_actions.h"
#include "dependencies/xresource_pipeline_v2/source/editor/xresource_editor_asset_browser.h"
#include "dependencies/xeditor_tools/src/xeditor_tools_camera.h"
#include "dependencies/xeditor_tools/src/xeditor_tools_grid.h"
#include "source/Tools/xgpu_imgui_breach.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_plugin_dlls.h"
#include "dependencies/xLIONRender/src/xlionrender_api.h"
#include "dependencies/xLIONCore/src/tags/xlioncore_tags.h"
#include "dependencies/xLIONCore/src/transform/xlioncore_transform.h"
#include "dependencies/xLIONCore/src/transform/xlioncore_hierarchy.h"
#include "dependencies/xLIONCore/src/physics/xlioncore_physics_character.h"     // (the follow camera finds the CharacterController with Player on)
#include "dependencies/ImGuizmo/src/ImGuizmo.h"
#include "source/Tools/Editor/xeditor_pick_cycle.h"     // click again without moving: what is behind (item 4, the Skeleton editor's)
#include "plugins/xlevel.plugin/source/Editor/xlevel_viewport_tools.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_scale_reference.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_tool_collider_box.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_tool_collider_shapes.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_tool_animation_bones.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_panel_level_properties.h"
#include "plugins/xlevel.plugin/source/Editor/xlevel_engine_copies.h"

#include <memory>
#include <limits>
#include <cmath>

namespace xlevel
{
    // The first build of a Game's DLL (a Game that has none this editor can load), made before a Level of the Game opens: a Level opened without the components of its scripts would silently drop them from
    // every entity that has one. The builder is a plugin state of its own that only builds (it is not any Level's).
    struct first_build
    {
        std::uint64_t                     m_Game = 0;
        std::unique_ptr<game_plugin_state> m_pBuilder;
    };

    // What the app shares between the Levels that are open: the maker of the copies of the engine DLLs and the gate Play waits on for its build. Every Level has its own game module (Game.dll, the Game it names,
    // loaded on its own copy of the core), its own core and its own render DLL: nothing of the engine is shared between Levels.
    struct level_services
    {
        engine::manager   Engines;      // makes the copies of the engine DLLs that each Level runs on (xlevel_engine_copies.h)
        play_gate         Gate;
        bool              bReady = false;

        // The Games whose first Game.dll is being built in the background. The editor is up and responsive meanwhile, but opening a Level of one of them (and the command pipe) waits for it.
        std::vector<first_build>      FirstBuilds;
        std::vector<std::uint64_t>    FailedFirstBuilds;        // their build failed: their Levels open anyway (without the module), and try the build again themselves
        bool              InitialBuild() const noexcept { return !FirstBuilds.empty(); }
    };

    inline level_services& Services() noexcept { static level_services s_Services; return s_Services; }

#if defined(XECS_BUILD_SHARED)
    // Whether the Game has script modules and no DLL this editor can load yet (and its first build has not failed): a Level of it waits for the build.
    inline bool GameNeedsFirstBuild(std::uint64_t Game) noexcept
    {
        if (!Game || ReadGame(Game).m_Modules.empty()) return false;
        const auto& Failed = Services().FailedFirstBuilds;
        if (std::find(Failed.begin(), Failed.end(), Game) != Failed.end()) return false;
        return !IsGamePluginUsable(ForGame(MakeScriptProjectPaths(), Game));
    }

    inline bool FirstBuildRunning(std::uint64_t Game) noexcept
    {
        const auto& Builds = Services().FirstBuilds;
        return std::any_of(Builds.begin(), Builds.end(), [&](const first_build& B) noexcept { return B.m_Game == Game; });
    }

    inline void StartFirstBuild(std::uint64_t Game) noexcept
    {
        if (FirstBuildRunning(Game)) return;
        auto pBuilder = std::make_unique<game_plugin_state>();
        pBuilder->m_Game  = Game;
        pBuilder->m_Paths = ForGame(MakeScriptProjectPaths(), Game);
        LogGamePlugin("Game.dll: no usable build - building in the background, the Levels of this Game open when it is ready");
        StartGameReload(*pBuilder);
        if (pBuilder->m_bBuilding) Services().FirstBuilds.push_back({ Game, std::move(pBuilder) });
    }

    // Once a frame: the builds that finished are taken (a failed one is remembered, so that its Levels do not wait for it for ever).
    inline void PumpFirstBuilds() noexcept
    {
        auto& Builds = Services().FirstBuilds;
        for (auto It = Builds.begin(); It != Builds.end(); )
        {
            auto& Builder = *It->m_pBuilder;
            if (Builder.m_BuildFuture.wait_for(std::chrono::seconds(0)) != std::future_status::ready) { ++It; continue; }
            const auto Result = Builder.m_BuildFuture.get();
            Builder.m_bBuilding = false;
            if (Result == build_result::Failed) Services().FailedFirstBuilds.push_back(It->m_Game);
            It = Builds.erase(It);
        }
    }

    // Blocks until the Game's first build is over (a command that opens a Level of it: the reply says what the Level has).
    inline void WaitFirstBuild(std::uint64_t Game) noexcept
    {
        while (FirstBuildRunning(Game)) { PumpFirstBuilds(); Sleep(20); }
    }
#endif

    // Called once by the shell, after every editor is gone and before the process ends.
    inline void ShutdownLevelServices() noexcept
    {
        auto& Svc = Services();
        if (!Svc.bReady) return;
#if defined(XECS_BUILD_SHARED)
        if (auto* pHost = xeditor::host::current()) pHost->withdraw<play_gate>();

        // A first build still running is stopped rather than waited for.
        for (auto& B : Svc.FirstBuilds) B.m_pBuilder->CancelBuild();
        for (auto& B : Svc.FirstBuilds) if (B.m_pBuilder->m_BuildFuture.valid()) B.m_pBuilder->m_BuildFuture.wait();
        Svc.FirstBuilds.clear();
#endif
        Svc.bReady = false;
    }

    struct session;
    // The shell hooks this to give every new Level editor its commands (the ones that are addressed to it by name).
    inline std::function<void(session&)> g_OnSessionCreated;

    // The Level editor's ACTIONS: what its keys, menus, toolbar buttons, the command palette and the command pipe reach.
    // An action is an xproperty function member; its identity is its path (Level/Save, Level/Viewport/ToolMove). Keys are
    // member_keys tags (defaults - the user's keymap replaces them), the "why not" is member_dynamic_reason. See
    // dependencies/actions.imgui. Each does exactly what the hand-written key check or toolbar lambda used to do.
    // What the mouse does in the Level editor's surfaces (listed on the mouse in the F1 view, and in the status line under the cursor).
    // Descriptions only: the viewport and the tree handle the mouse themselves, as before.
    namespace gestures
    {
        using namespace ximgui::actions;
        inline constexpr gesture viewport[] =
        { { 0,             mouse_input::Left,   mouse_kind::Click,  "Select",      "Selects the entity under the mouse; clicking empty ground clears the selection." }
        , { ImGuiMod_Ctrl, mouse_input::Left,   mouse_kind::Click,  "Add / remove","Adds the entity under the mouse to the selection, or takes it out." }
        , { 0,             mouse_input::Left,   mouse_kind::Drag,   "Gizmo",       "Drag a handle of the gizmo to move, rotate or scale the selected entity (Q W E R choose the tool)." }
        , { 0,             mouse_input::Right,  mouse_kind::Drag,   "Look around", "Fly: turns the camera where it is. Orbit: turns it around its target." }
        , { 0,             mouse_input::Right,  mouse_kind::Drag,   "Fly",         "Keep it held and press W A S D to move, Q down, E up (Shift: faster).", "W A S D Q E" }
        , { 0,             mouse_input::Middle, mouse_kind::Drag,   "Pan",         "Slides the camera sideways and up / down (Fly: at the fly speed)." }
        , { 0,             mouse_input::Wheel,  mouse_kind::Scroll, "Speed / Zoom","Fly: changes the flying speed in meters per second. Orbit: moves the camera toward or away from its target." } };

        inline constexpr gesture tree[] =
        { { 0,             mouse_input::Left,   mouse_kind::Click,  "Select",      "Selects the entity (when the button is released, so a drag can start from the row)." }
        , { ImGuiMod_Ctrl, mouse_input::Left,   mouse_kind::Click,  "Add / remove","Adds the entity to the selection, or takes it out." }
        , { 0,             mouse_input::Left,   mouse_kind::Click,  "Rename",      "Double-click the name of an entity to rename it (F2 too). A single click only selects." }
        , { 0,             mouse_input::Left,   mouse_kind::Drag,   "Move",        "Drag an entity onto a folder, or onto the Level row to take it out of its folder." }
        , { 0,             mouse_input::Right,  mouse_kind::Click,  "Menu",        "Opens the menu of the row." } };
    }

    struct session_actions
    {
        session* m_pS = nullptr;        // xproperty creates objects by default construction, so the owner is a pointer set by the session
        session_actions() noexcept = default;
        explicit session_actions(session& S) noexcept : m_pS(&S) {}
        session& S() const noexcept { return *m_pS; }

        void        Save()       noexcept;      const char* WhyNoSave() const noexcept;
        void        SaveAll()    noexcept;
        void        Undo()       noexcept;      const char* WhyNoUndo() const noexcept;
        void        Redo()       noexcept;      const char* WhyNoRedo() const noexcept;
        void        Delete()     noexcept;      const char* WhyNoDelete() const noexcept;
        void        Rename()     noexcept;      const char* WhyNoRename() const noexcept;
        void        Play()       noexcept;      const char* WhyNoPlay()   const noexcept;
        void        Stop()       noexcept;      const char* WhyNoStop()   const noexcept;
        void        ToolSelect() noexcept;
        void        ToolMove()   noexcept;
        void        ToolRotate() noexcept;
        void        ToolScale()  noexcept;
        const char* WhyNoTool()  const noexcept;

        XPROPERTY_DEF
        ( "Level", session_actions
        , obj_action<"Save", &session_actions::Save
            , member_help<"Saves the Level and the Scenes it may write">
            , ximgui::actions::member_keys<"Ctrl+S", true>
            , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoSave(); }> >
        , obj_action<"SaveAll", &session_actions::SaveAll
            , member_help<"Saves everything in the editor that has unsaved work, whoever owns it: the open editors and the renames and moves of the resource view">
            , ximgui::actions::member_keys<"Ctrl+Shift+S", true> >
        , obj_action<"Undo", &session_actions::Undo
            , member_help<"Undoes the last change to this Level">
            , ximgui::actions::member_keys<"Ctrl+Z">
            , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoUndo(); }> >
        , obj_action<"Redo", &session_actions::Redo
            , member_help<"Redoes the change that was just undone">
            , ximgui::actions::member_keys<"Ctrl+Y,Ctrl+Shift+Z">
            , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoRedo(); }> >
        , obj_action<"Play", &session_actions::Play
            , member_help<"Starts playing this Level (or resumes it)">
            , ximgui::actions::member_keys<"F5">
            , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoPlay(); }> >
        , obj_action<"Stop", &session_actions::Stop
            , member_help<"Stops playing and puts the Level back as it was">
            , ximgui::actions::member_keys<"Shift+F5">
            , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoStop(); }> >
        , obj_scope<"Entity"
            , obj_action<"Delete", &session_actions::Delete
                , member_help<"Deletes the selected entity and everything under it (undoable)">
                , ximgui::actions::member_keys<"Delete">
                , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoDelete(); }> >
            , obj_action<"Rename", &session_actions::Rename
                , member_help<"Renames the selected entity in the Level tree">
                , ximgui::actions::member_keys<"F2">
                , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoRename(); }> >
            >
        , obj_scope<"Viewport"
            , obj_action<"ToolSelect", &session_actions::ToolSelect
                , member_help<"Select tool (while a viewport tool is editing: finishes it)">
                , ximgui::actions::member_keys<"Q">
                , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoTool(); }> >
            , obj_action<"ToolMove", &session_actions::ToolMove
                , member_help<"Move tool (while a viewport tool is editing: Move mode)">
                , ximgui::actions::member_keys<"W">
                , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoTool(); }> >
            , obj_action<"ToolRotate", &session_actions::ToolRotate
                , member_help<"Rotate tool (while a viewport tool is editing: Rotate mode)">
                , ximgui::actions::member_keys<"E">
                , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoTool(); }> >
            , obj_action<"ToolScale", &session_actions::ToolScale
                , member_help<"Scale tool (while a viewport tool is editing: Resize mode)">
                , ximgui::actions::member_keys<"R">
                , member_dynamic_reason<+[](const session_actions& A) noexcept -> const char* { return A.WhyNoTool(); }> >
            >
        )
    };
    XPROPERTY_REG(session_actions)
    XIMGUI_ACTIONS_OWNER(session_actions)

    // This editor's world: a fresh one with its systems, project paths, System Registry order and inspector
    // wiring. Ported from source/Editors/LevelEditor/LevelEditor_AppWorld.h's app::CreateWorld - component types
    // are registered once for the whole process (RegisterHostComponents, below), not per world.
    struct session : xeditor::resource_editor
    {
        LevelDocument                              m_Document;
        xundo::system                              m_Undo;
        level_state                                m_State;
        // The copies of the engine DLLs this Level runs on (xlevel_engine_copies.h): its own core and its own render DLL, so that nothing of the engine is shared with another Level. Null when they could not be
        // made: the Level then runs on the originals (LIONCore.dll, LIONRender.dll), like before there were copies.
        std::shared_ptr<engine::engine_set>        m_pSet = MakeEngineSet();
        const wchar_t* CoreModule()   const noexcept { return m_pSet ? m_pSet->m_Core.c_str() : engine::kCoreNameW; }
        const wchar_t* RenderModule() const noexcept { return m_pSet && !m_pSet->m_Render.empty() ? m_pSet->m_Render.c_str() : engine::kRenderNameW; }
        static std::shared_ptr<engine::engine_set> MakeEngineSet() noexcept
        {
            std::string Why;
            auto pSet = Services().Engines.Make(Why);
            if (!pSet) LogGamePlugin(std::format("Engine copies: {} - this Level runs on the original DLLs", Why));
            return pSet;
        }

        // The ECS of this Level: the editor interface of the core (what runs xECS code), its game (the game manager - the ECS instance the Level is loaded into - and the time, which the speed slider sets).
        ecs_editor_ptr                             m_pEcs = CreateEcsEditor(CoreModule());
        xlioncore::game&                           m_Game = m_pEcs->Game();
        render_editor_ptr                          m_pRender = CreateRenderEditor(RenderModule());      // draws and picks this world (the render DLL of the same copy of the core)
        std::unique_ptr<xecs::game_mgr::instance>& m_pGameMgr = m_Game.m_pGameMgr;
        std::wstring                               m_ProjectPath;
        xgpu::device*                              m_pDevice = nullptr;   // null in headless builds - see resource_editor's own comment on m_pDevice

        game_plugin_state                          m_GamePlugin;                       // the game module of THIS Level: its Game's Game.dll, on its own copy of the core
        xresource::full_guid                       m_LevelGuid;                        // the Level this editor is for (empty: the stand-in editor that is used when no Level is open)
        editor_tabs::window_names                  m_Names;                            // this editor's own window ids
        std::uint32_t                              m_SeenBuildSeq = 0;                 // the last finished Game.dll build this editor reacted to
        bool                                       m_bOpenRequested = false;           // a Level was asked for (closing it closes this editor)
        std::string                                m_OpenError;                        // why a prefab could not be opened as the document (the OpenPrefab command says it)
        bool isScene() const noexcept { return m_LevelGuid.m_Type == xecs::scene::type_guid_v && !m_LevelGuid.m_Instance.empty(); }     // a Scene Editor: its document is a Scene opened by itself
        bool isPrefab() const noexcept { return m_LevelGuid.m_Type == xecs::prefab::type_guid_v && !m_LevelGuid.m_Instance.empty(); }     // a Prefab Editor: its document is a prefab
        xecs::prefab::mgr::save_redirect           m_PrefabRedirect;                   // one writer per prefab: what the core asks before it writes a prefab, and hands the saved state to

        level_context                              m_CmdContext{ m_State, m_pGameMgr, m_Undo };
        scene_sanity_scanner                       m_SceneScanner{ m_CmdContext };

        xproperty::inspector                       m_EntityInspector{ "Inspector" };
        // The middle of this Level's editor, from its last frame: the modals of the session open there (null until the editor has drawn once, then they ask the dock tree as before)
        ImVec2                                     m_EditorCenter{ 0.0f, 0.0f };
        bool                                       m_bEditorCenter = false;
        const ImVec2* ModalCenter() const noexcept { return m_bEditorCenter ? &m_EditorCenter : nullptr; }
        xlevel::level_properties_panel             m_LevelView;     // what the Inspector shows while the Level is selected in the tree
        xscene::entity_inspector_bridge            m_InspectorBridge;

        // Scene tool state + the "Editor"/"Scene" toolbars (ported from LevelEditor_AppToolbars.h - these read
        // State/CmdContext/pGameMgr/GamePlugin directly, so they had to move here with the rest of the world/
        // document ownership rather than staying behind in the shell as originally sketched in stage (a)).
        int                                          m_SceneTool = 0; // Q=select, W=move, E=rotate, R=scale, F=frame
        session_actions                              m_Actions{ *this };      // the keys/menu/toolbar actions (see session_actions)
        bool                                         m_bPivotCenter = true;
        bool                                         m_bLocalSpace  = false;
        xlionrender::view_options                    m_ViewOptions;              // the viewport's GI view (the toolbar's GI menu): drawn, never saved
        std::string                                  m_DebugImageShown;          // the image the view shows instead of the frame ("": the frame), read every 30 frames
        int                                          m_DebugImageCheck = 0;
        std::string                                  m_DebugImageMode = "auto";  // the GI menu's Image: how the next image shown is drawn (DebugView -Mode)
        xeditor::mesh_budget::state                  m_MeshBudget;               // the toolbar's Boxes and Budget (huge meshes): drawn, never saved
        std::string                                  m_CullStats;                // the GPU culling's last numbers (DescribeScene's GPUCull lines), for the toolbar's hints
        std::vector<xlionrender::wire_box>           m_NotDrawnBoxes;            // what the last RenderScene did not draw the inside of: drawn as lines over the viewport
        ximgui::toolbar::toolbar_host_state          m_EditorToolbarHost{ {}, false, [](const char* pText) noexcept { xeditor::hint::Text("%s", pText); } };      // its tooltip is the editors' hint window
        char                                         m_ToolbarHandlerName[48] = {};
        bool                                         m_bToolbarHandler = false;

        // Gizmo drag state (Move/Rotate/Scale tools) - persists across frames while ImGuizmo::IsUsing()
        // is true, so the Translate/Rotate/Scale command is Execute()'d exactly once on mouse-release
        // (Before = value captured when the drag started), not once per frame.
        bool                                         m_bGizmoWasUsing     = false;
        xmath::fvec3                                 m_GizmoBeforePosition{};
        xmath::fquat                                 m_GizmoBeforeRotation{};
        xmath::fvec3                                 m_GizmoBeforeScale{};

        // Per-component viewport tools ("Edit Collider", ...) - see xlevel_viewport_tools.h. While one is
        // active it owns the W/E/R keys and the gizmo; the Transform gizmo steps aside.
        viewport_tools::editor                       m_ToolEditor;
        scale_reference                              m_ScaleRefs;            // the toolbar's human figures (editor only: not in the Level)
        xecs::scene::permanent_id                    m_ScaleRefsLastEntity = xecs::scene::invalid_permanent_id_v;   // an entity selected after a figure was deselects the figure
        bool                                         m_bLevelWritable = true;     // last frame's, for the Inspector toggle
        std::function<void(xproperty::inspector&, const xproperty::type::object&, void*, std::string_view, int)> m_OnArrayElementRender;
        std::function<void(xproperty::inspector&, const xproperty::type::object&, void*, std::string_view)> m_OnScaleRow;
        std::function<void(xproperty::inspector&, const xproperty::type::object&, void*, std::string_view, const xproperty::any&, bool&)> m_OnBoneField;

        // The "Editor" viewport's own camera + ground grid - every other 3D editor already shares these
        // via xeditor_tools; the Level Editor never had a camera or a grid at all before this.
        xeditor_tools::camera                       m_Camera = [] { xeditor_tools::camera C; C.m_State.m_Mode = xeditor_tools::camera_mode::FLY; C.m_State.m_FovDeg = 60.0f; C.m_bSubject = false; return C; }();     // the level starts flying (F: orbit)
        bool                                        m_bFollowCam    = false;     // Play: the camera orbits the stick-driven character (V toggles; C is crouch since the port thread 3cd6f56)
        xeditor_tools::camera                       m_GameCamera    = m_Camera;  // the Game window's own camera (Tomas 2026-12-04: a Game View is its own window; the editor's view keeps the editor camera)
        bool                                        m_bGameFollowing = false;    // (the Game window's camera has been placed behind the player this Play)
        xecs::component::entity                     m_PlayerEntity{};            // (the follow camera's target: the entity whose CharacterController has Player on - found once, kept while valid)
        int                                         m_PlayerSearchWait = 0;      // (frames until the next search when none was found: the scan is over every open scene's entities)
        char                                        m_GameWindowName[256] = {};     // (256: at 80 the longer titles cut the ###id off - two different Game windows, Tomas 11:12Z)
        bool                                        m_bGameViewSaid = false;
        bool                                        m_bGameCaptured = false, m_bGameWarped = false, m_bGameCamSet = false, m_bWasPlaying = false, m_bFocusGame = false, m_bFocusEditor = false;     // (the Game view holds the mouse: hidden, at its centre - Esc releases)     // (its first frame is logged once)
        bool                                        m_bFollowing    = false;    // it did last frame (the first frame sets the orbit)
        xecs::scene::permanent_id                   m_CameraAimedAt = xecs::scene::invalid_permanent_id_v;     // the selection the camera last turned to look at
        xmath::fvec3                                m_AimTarget     = {};                                      // a point the camera is to look at (Edit in Context: where the instance is), taken by the next frame of the viewport
        bool                                        m_bAimPending   = false;
        // The fade of the context scenes of a Prefab Editor (what the render puts over them): the color of the viewport's background, read when the frame is queued.
        float                                       m_FadeColor[3]  = { 0.15f, 0.15f, 0.15f };

        // The camera turns to look at a new selection without moving: the eye stays where it is, the angles (and the distance to the orbit
        // point) glide from what they are to what looks at the entity.
        struct camera_glide
        {
            xmath::fvec3 m_Eye   = xmath::fvec3::fromZero();
            float        m_Pitch = 0, m_Yaw = 0, m_Distance = 0;       // where the glide started
            float        m_dPitch = 0, m_dYaw = 0, m_dDistance = 0;    // how far it goes
            float        m_T = 1.0f;                                   // how far along it is (1 = arrived)
        }                                           m_CameraGlide;
        xeditor_tools::grid                          m_Grid;
        bool                                         m_bShowGrid = true;        // the toolbar's Grid menu (m_Grid.m_FillAlpha: how solid its grey is)
        float                                        m_GridViewW = 1, m_GridViewH = 1;   // the view RenderScene drew (pixels): the grid's jitter match
        static constexpr float                       kEditorToolbarWidth      = 570.0f;
        static constexpr float                       kSceneToolbarWidth       = 720.0f;      // with the Boxes and Budget, the Cull, Occl and Freeze of xeditor_mesh_budget.h
        static constexpr float                       kEditorToolbarHeight     = 20.0f;
        static constexpr float                       kEditorToolbarFontScale  = 1.0f;
        static constexpr float                       kEditorToolbarItemSpacing = 2.0f;

        std::vector<std::unique_ptr<xecs::scene::instance>> m_ReloadCapture;   // scenes held across a Game.dll reload

        // Registers this session's own demo content - kept as a plain static function (not inlined at each of
        // the two call sites below) so PollGameReload can re-run the exact same registration after a reload,
        // matching what construction does.
        void RegisterHostComponents(xecs::game_mgr::instance& GameMgr) noexcept
        {
            if (auto* pEcs = xlioncore::EditorOf(GameMgr)) pEcs->RegisterHostComponents();       // the editor's components and the core's own, inside the copy of the core the world belongs to
            RegisterEngineDLLComponents(GameMgr, RenderModule());
        }

        // Not static (unlike RegisterHostComponents, passed around as a bare function pointer by
        // PollGameReload) - needs m_pDevice to know whether to register LIONRender's own system.
        void RegisterHostSystems(xecs::game_mgr::instance& GameMgr) noexcept
        {
            if (auto* pEcs = xlioncore::EditorOf(GameMgr)) pEcs->RegisterHostSystems();           // the systems of the core (the demo ones and the physics): locks the component types

            // LIONRender's component (Primitive) is registered unconditionally above
            // (RegisterHostComponents) so headless scenes still carry the data - but headless has no
            // device/window to draw with, so its render SYSTEM never runs there.
            if (m_pDevice) RegisterEngineDLLSystems(GameMgr, RenderModule());
            else           RegisterEngineDLLCpuSystems(GameMgr, RenderModule());     // (E61: no device - animation and ragdoll still run, only drawing does not)

            // The editor does not sync its own copies of the bit ids (info_v<T>.m_BitID of the types it names: static_tag, transform, prefab_instance, entity_reference): they are per-BINARY, and with
            // several copies of the core in one process none of them would be the right one. Whatever the editor needs of a component it asks the xECSEditor of the Level's copy of the core (HasComponent,
            // ComponentOf, ChangeComponents...); the ECS gates (documentation/Editors/ecs_link_gate.md) keep it that way.
        }

        // One writer per prefab (prefabs_plan.md 3.7): while another Prefab Editor holds the prefab, a save of it from this editor's world (Apply Overrides of an instance, its undo) does not
        // write the file: the core asks here first, and the saved state goes to that editor, which takes it as an undo step of its document.
        static level_context* PrefabHeldElsewhere(void* pUser, xecs::prefab::guid Prefab) noexcept
        {
            auto* pSelf = static_cast<session*>(pUser);
            for (auto* pContext : g_LevelContexts)
                if (pContext != &pSelf->m_CmdContext && pContext->State().isPrefabEditor() && pContext->State().m_CurrentPrefab == Prefab && !pContext->State().isPlaying())
                    return pContext;
            return nullptr;
        }
        static bool TakesPrefab(void* pUser, xecs::prefab::guid Prefab) noexcept { return PrefabHeldElsewhere(pUser, Prefab) != nullptr; }
        // This editor's world wrote the prefab's file (Apply Overrides, its undo, Make Prefab...): the other editors bring their instances of it up to date (live update, prefabs_plan.md
        // phase 6). Its own world's are the writer's to update (Apply does).
        static void PrefabSaved(void* pUser, xecs::prefab::guid Prefab) noexcept { xlevel::LiveUpdatePrefabElsewhere(&static_cast<session*>(pUser)->m_State, Prefab); }
        // The holder takes the saved state as one undoable step. When it cannot (its document breaks a rule of a prefab, so it has no snapshot to undo to; the command is refused or fails), the
        // file is the truth: the saved state is written to the prefab's own folder, and the editor is put in step with it - reloaded when it has nothing unsaved, left dirty (and told) when it has.
        // Never "clean, yet different from the file". False only when nobody wrote the state.
        static bool DeliverPrefab(void* pUser, xecs::prefab::guid Prefab, const std::wstring& Folder) noexcept
        {
            std::error_code Ec;
            auto* pHolder = PrefabHeldElsewhere(pUser, Prefab);
            if (pHolder != nullptr)
            {
                auto& State = pHolder->State();
                // What the document is now, to go back to if the step fails half way (a document that breaks a rule cannot be written: then it cannot take the step).
                const auto Safe = xlevel::NewPrefabSnapshotFolder(State);
                if (!xlevel::WritePrefabDocumentTo(pHolder->World(), State, Safe))
                {
                    const std::string Cmd = std::format("ReplacePrefabDocument -Folder {}", xeditor::Quote(std::filesystem::path(Folder).string()));
                    xlevel::AdoptPrefabSnapshot(State, Folder);
                    if (xlevel::TryGateLevelMutation(pHolder->m_Undo, Cmd))
                    {
                        const std::string Error = pHolder->m_Undo.Execute(Cmd);
                        if (Error.empty()) return true;
                        xeditor::NotifyToast(std::format("The prefab editor could not take the change ({}): the prefab is written instead", Error));
                        (void)xlevel::ReadPrefabDocumentFrom(pHolder->World(), State, Safe);          // what the failed step may have unloaded
                    }
                }
            }

            // The fallback: the file takes it.
            const auto Own = xlevel::PrefabFolder(xlevel::ProjectRoot().wstring(), Prefab.m_Instance.m_Value);
            const bool bWritten = xlevel::CopyPrefabFolder(Folder, Own);
            if (bWritten) PrefabSaved(pUser, Prefab);           // the other editors (the holder's context scenes too) bring their instances up to date
            if (bWritten && pHolder != nullptr)
            {
                auto& State = pHolder->State();
                if (!xlevel::HasUnsavedDocumentChanges(State, pHolder->m_Undo))
                    (void)xlevel::ReadPrefabDocumentFrom(pHolder->World(), State, Own);
                else
                {
                    // It keeps its own unsaved changes, and stays unsaved whatever is undone: undoing back to where it was clean would leave it "clean" with a document that is not the file.
                    State.m_CleanUndoIndex = -1;
                    xeditor::NotifyToast("The prefab was changed (Apply Overrides) while its editor has unsaved changes: the file has the change, the editor keeps its own - saving it overwrites the change; close it without saving to take the change");
                }
            }
            std::filesystem::remove_all(std::filesystem::path(Folder), Ec);
            return bWritten;
        }

        session(xresource::full_guid Guid, xresource_editor::library::guid /*LibraryGuid*/, xgpu::device* pDevice) noexcept
            : m_pDevice(pDevice)
        {
            m_LevelGuid = Guid;
            m_Names.Init(Guid.m_Instance.m_Value, Guid.m_Type == xecs::prefab::type_guid_v, Guid.m_Type == xecs::scene::type_guid_v);

            if (auto Err = m_Undo.Init({}, false); !Err.empty())
                xeditor::NotifyModal(std::format("Level session xundo Init failed: {}", Err));
            m_Document.Bind(m_CmdContext);

            // No copies of the engine (a sanitizer build): this Level shares the original core with the other editors, and the registry of that core was locked by the worlds that are
            // already there (the idle editor's, at startup); a locked registry refuses the Game's components. Their worlds go away for the moment, the registry is reset, and they get
            // a world again below, once this Level has registered its Game. (Two Levels open at once do not work in that build: the first one is left with an empty world.)
            std::vector<level_context*> Released;
            if (!m_pSet && !m_LevelGuid.m_Instance.empty())
            {
                for (auto* pOther : g_LevelContexts) if (pOther->m_ReleaseWorld) { pOther->m_ReleaseWorld(); Released.push_back(pOther); }
                if (!Released.empty()) m_pEcs->ResetRegistrations();
            }

            m_pEcs->CreateWorld();
            m_PrefabRedirect = { this, &session::TakesPrefab, &session::DeliverPrefab, &session::PrefabSaved };
            m_pEcs->SetPrefabSaveRedirect(&m_PrefabRedirect);
            RegisterHostComponents(*m_pGameMgr);

            m_ProjectPath = xresource_editor::g_LibMgr.m_ProjectPath;   // the project the shell opened (the one asked for, or the example project): it has opened it by the time Open() can run

            // The game module of THIS Level: the Game the Level names, built and loaded on this Level's own copy of the core (no Level, or a Level that names no Game, has none: no scripts, no components of
            // any module, no systems of one). Never blocks startup on a build:
            //  - a Game with no script modules has nothing to build or load at all;
            //  - a usable Game.dll (built by this configuration) is loaded right away, even if its sources changed -
            //    the rebuild then runs in the background and swaps it in like any other reload;
            //  - no usable Game.dll: the first one was built before this Level opened (GameNeedsFirstBuild, see the app frame); a build that failed is tried again here.
            m_GamePlugin.m_CoreModule   = CoreModule();
            m_GamePlugin.m_RenderModule = RenderModule();
            m_GamePlugin.m_pCoreSet     = m_pSet;                                           // keeps the copies alive for as long as the Game.dll bound to them
            if (isScene()) xlevel::GiveSceneAGameIfNone(m_LevelGuid.m_Instance.m_Value);          // a Scene names no Game: it works under the Level's (or the project's only one), in memory
            if (isPrefab()) xlevel::GivePrefabAGameIfNone(m_LevelGuid.m_Instance.m_Value);          // a prefab that names none works under the Level's Game (or the project's only one), in memory
            m_GamePlugin.m_Game         = m_LevelGuid.m_Instance.empty() ? 0 : xlevel::GameOfDocument(m_LevelGuid);          // the Game the Level names, or the one the prefab plays with
#if defined(XECS_BUILD_SHARED)
            {
                auto& Svc = Services();
                m_GamePlugin.m_Paths = xlevel::MakeScriptProjectPaths();
                if (!Svc.bReady)
                {
                    Svc.Gate.m_IsBuilding = [](const level_context& Ed) noexcept { return Ed.m_pGamePlugin && Ed.m_pGamePlugin->m_bBuilding; };           // of the Level that wants to play
                    Svc.Gate.m_StartBuild = [](level_context& Ed) noexcept { if (Ed.m_pGamePlugin) xlevel::StartGameReload(*Ed.m_pGamePlugin); };
                    Svc.Gate.m_WhyNotPlay = [](const level_state& State) -> std::string
                    {
                        std::vector<std::uint64_t> Scenes;
                        for (auto& S : State.m_OpenScenes) Scenes.push_back(S.m_Instance.m_Value);
                        if (State.isSceneEditor()) return xlevel::StatusOfSceneGame(State.m_CurrentScene.m_Instance.m_Value).m_Issue;
                        if (State.isPrefabEditor())          // the prefab and the scenes it is tested against: the Game the prefab names has to list what they need
                        {
                            for (auto& S : State.m_ContextScenes) Scenes.push_back(S.m_Instance.m_Value);
                            return xlevel::StatusOfPrefabGame(State.m_CurrentPrefab.m_Instance.m_Value, Scenes).m_Issue;
                        }
                        return xlevel::StatusOfLevelGame(State.m_CurrentLevel.m_Instance.m_Value, Scenes).m_Issue;
                    };
                    if (auto* pHost = xeditor::host::current()) pHost->provide(Svc.Gate);
                    Svc.bReady = true;
                }
                m_GamePlugin.m_Paths = xlevel::ForGame(m_GamePlugin.m_Paths, m_GamePlugin.m_Game);     // its own game project, build and DLL
                xlevel::RemoveLegacyScriptFolder(m_GamePlugin.m_Paths);

                if (!m_GamePlugin.m_Game || xlevel::ReadGame(m_GamePlugin.m_Game).m_Modules.empty())
                {
                    m_GamePlugin.m_LastStatus = m_GamePlugin.m_Game ? "Game.dll: the Game has no script modules - nothing to build or load" : "Game.dll: no Game - nothing to build or load";
                    xlevel::LogGamePlugin(m_GamePlugin.m_LastStatus);
                }
                else
                {
                    if (xlevel::IsGamePluginUsable(m_GamePlugin.m_Paths))
                        xlevel::LoadGamePluginComponents(*m_pGameMgr, m_GamePlugin, /*Generation*/ 1);

                    if (xlevel::IsGamePluginStale(m_GamePlugin.m_Paths, xlevel::GetLatestModuleSourceWriteTime(m_GamePlugin.m_Paths)))
                    {
                        xlevel::LogGamePlugin(m_GamePlugin.isLoaded()
                            ? "Game.dll: sources changed - rebuilding in the background, the current build stays loaded until then"
                            : "Game.dll: no usable build - building in the background, Levels open when it is ready");
                        xlevel::StartGameReload(m_GamePlugin);
                    }
                }
            }
            m_SeenBuildSeq = m_GamePlugin.m_ResultSeq;
#else
            if (auto& Svc = Services(); !Svc.bReady)
            {
                xlevel::LogGamePlugin("Game.dll: this build was configured without XECS_BUILD_SHARED_LIBRARY - Game.dll support is disabled, Play just ticks the host's own systems.");
                Svc.bReady = true;
            }
#endif
            RegisterWorldSystems();

            for (auto* pOther : Released) if (pOther->m_RestoreWorld) pOther->m_RestoreWorld();

            m_pGameMgr->m_SceneMgr.m_ProjectPath  = m_ProjectPath;
            m_pGameMgr->m_SceneMgr.m_pModuleOfComponent = &xlevel::ResolveComponentModule;      // a scene's ComponentDeps.txt names the module of each component
            m_pGameMgr->m_SceneMgr.m_pModuleOfComponentUser = &m_GamePlugin;                    // of this Level's game module
            m_pGameMgr->m_LevelMgr.m_ProjectPath  = m_ProjectPath;
            m_pGameMgr->m_PrefabMgr.m_ProjectPath = m_ProjectPath;
            m_pGameMgr->m_SystemMgr.m_ProjectPath = m_ProjectPath;
            if (auto Err = m_pGameMgr->m_SystemMgr.Load(); Err)
                xeditor::NotifyToast(std::format("Failed to load System Registry order: {}", Err.getMessage()));

            m_EntityInspector.m_Settings.m_bRenderBackgroundDepth = false;
            m_EntityInspector.m_Settings.m_bRenderLeftBackground  = false;
            m_EntityInspector.m_Settings.m_bRenderRightBackground = false;
            m_EntityInspector.m_Settings.m_FramePadding      = ImVec2(4.0f, 3.0f);
            m_EntityInspector.m_Settings.m_ItemSpacing       = ImVec2(1.0f, 1.0f);
            m_EntityInspector.m_Settings.m_TableFramePadding = ImVec2(4.0f, 1.0f);
            xeditor::BindInspectorHints(m_EntityInspector);        // property help is the editors' hint window
            xresource_editor::WireResourcePickerCallbacks(m_EntityInspector);
            m_InspectorBridge.RegisterCallbacks(m_EntityInspector, m_CmdContext);

            // Per-element viewport-tool toggles ("Edit Collider" on each PhysicsColliderBox box row).
            // m_ComponentMap maps the live instance back to its component type (the bridge keeps it current).
            m_OnArrayElementRender = [this](xproperty::inspector&, const xproperty::type::object&, void* pInstance, std::string_view ArrayPath, int Index)
            {
                auto It = m_InspectorBridge.m_ComponentMap.find(pInstance);
                if (It == m_InspectorBridge.m_ComponentMap.end()) return;
                m_ToolEditor.RenderInspectorToggle(m_State, *It->second, ArrayPath, Index, !m_bLevelWritable || m_State.isPlaying());
            };
            m_EntityInspector.m_OnArrayElementRender.Register(m_OnArrayElementRender);

            // Transform/Scale header row: after its label, a right-aligned sticky "Lock" toggle bound to
            // transform::m_EditorLockScale (see transform::setScaleAxis). A plain field write - not undoable.
            m_OnScaleRow = [this](xproperty::inspector&, const xproperty::type::object&, void* pInstance, std::string_view Path)
            {
                if (Path != "Transform/Scale") return;
                auto It = m_InspectorBridge.m_ComponentMap.find(pInstance);
                if (It == m_InspectorBridge.m_ComponentMap.end() || It->second->m_Guid.m_Value != xlioncore::transform::typedef_v.m_Guid.m_Value) return;

                auto& T = *static_cast<xlioncore::transform*>(pInstance);
                // The same toggle every scale-like property has (xeditor::ScaleLockToggle); here it is off while the level can not be edited
                if (xeditor::ScaleLockToggle(T.m_EditorLockScale, !m_bLevelWritable || m_State.isPlaying())) T.m_EditorLockScale = !T.m_EditorLockScale;
            };
            m_EntityInspector.m_OnLeftColumnAppend.Register(m_OnScaleRow);

            // KUX1 (R66): the Animation component's bone fields as pickers of the character's bones (source/Tools/Editor/xeditor_bone_field.h)
            m_OnBoneField = [this](xproperty::inspector& I, const xproperty::type::object& O, void* pInstance, std::string_view Path, const xproperty::any& V, bool& bHandled)
            {
                if (!xeditor::bone_field::IsBoneField(Path)) return;
                if (!m_bLevelWritable || m_State.isPlaying()) return;           // (read only: the plain field)
                xeditor::bone_field::Draw(I, O, pInstance, Path, V, bHandled);
            };
            m_EntityInspector.m_OnCustomRenderReplaceValue.Register(m_OnBoneField);

            m_GamePlugin.m_Events.m_OnCollectRequiredComponents.Register<&session::CollectRequiredComponents>(*this);
            m_GamePlugin.m_Events.m_OnBeforeReload.Register<&session::BeforeReload>(*this);
            m_GamePlugin.m_Events.m_OnAfterReload.Register<&session::AfterReload>(*this);

            m_CmdContext.m_pGamePlugin = &m_GamePlugin;
            // A prefab made here plays with the Game this editor works under: the Game of its Level (or of the prefab it was made in), until it is given another (SetPrefabGame).
            m_CmdContext.m_OnPrefabMade = [this](xresource::full_guid Prefab) noexcept
            {
                const auto Game = m_State.isSceneEditor() ? xlevel::GameOfScene(m_State.m_CurrentScene.m_Instance.m_Value)
                                : m_State.isPrefabEditor() ? xlevel::GameOfPrefab(m_State.m_CurrentPrefab.m_Instance.m_Value)
                                : m_State.m_CurrentLevel.empty() ? std::uint64_t{ 0 } : xlevel::GameOfLevel(m_State.m_CurrentLevel.m_Instance.m_Value);
                if (Game) if (auto Why = xlevel::WritePrefabGame(xlevel::ProjectRoot().wstring(), Prefab.m_Instance.m_Value, Game); !Why.empty())
                    xeditor::NotifyToast(std::format("The new prefab could not be given the Game it was made under: {}", Why));
            };
            // The prefab row of the Entity Properties (Edit In Context / Edit Alone): the command goes through the queue the Level Tree's "Edit in Context" uses (PumpLevels runs it), and the refusals are the command's
            m_CmdContext.m_QueueCommand = [this](std::string Command) noexcept { xlevel::QueueLevelCommand(&m_CmdContext, std::move(Command)); };
            m_CmdContext.m_QueueOpenPrefab = [](std::uint64_t Prefab) noexcept { xlevel::QueueOpenLevel(xresource::full_guid{ .m_Instance = { Prefab }, .m_Type = xecs::prefab::type_guid_v }); };
            m_CmdContext.m_WhyNotEditPrefab = [this](bool bInContext, std::uint64_t Prefab) -> std::string
            {
                if (!bInContext) return {};                                  // Edit Alone: opens the prefab in its own editor (one already open is brought to the front)
                if (m_State.isPlaying())      return "Not while playing: stop the game first.";
                if (m_State.isPrefabEditor()) return "An instance inside a prefab is not edited in context yet.";
                for (auto* pOther : xlevel::g_LevelContexts)
                    if (pOther->State().isPrefabEditor() && pOther->State().m_CurrentPrefab.m_Instance.m_Value == Prefab) return "This prefab is already open in an editor: close it first, or use Edit Alone to go to it.";
                return {};
            };
            m_CmdContext.m_GameSolution = [this]() { return xlevel::GameSolutionIn(m_GamePlugin.m_Paths.m_BuildDir); };
            m_CmdContext.m_PickPixel = [this](int X, int Y) -> std::string
            {
                if (!m_pRender) return "PickPixel: this Level has no render module";
                float Dist = 0.0f;
                const auto Hit = m_pRender->PickPixel(m_pGameMgr.get(), X, Y, &Dist);
                if (Hit != xecs::component::entity::invalid_entity_v)
                    for (auto& SceneGuid : m_State.m_OpenScenes)
                        if (auto* pScene = m_pGameMgr->m_SceneMgr.Find(SceneGuid))
                            if (auto It = pScene->m_RuntimeToLocal.find(Hit); It != pScene->m_RuntimeToLocal.end())
                                return std::format("PickPixel: hit\nScene={}\nId={}", xscene::commands::FormatSceneGuid(SceneGuid), xscene::commands::FormatEntityId(It->second));
                return Hit != xecs::component::entity::invalid_entity_v ? std::format("PickPixel: entity {:x}, in no open scene", Hit) : "PickPixel: nothing";
            };
            m_CmdContext.m_FireBox = [this](const xmath::fvec3& Origin, const xmath::fvec3& Dir) -> std::string
            {
                if (m_State.m_PlayState != xlevel::level_state::play_state::Playing) return "FireBox: only in Play";
                return ShootBox(Origin, Dir);
            };
            m_CmdContext.m_Hand = [this](const std::string& Op, const xmath::fvec3& A, const xmath::fvec3& B) -> std::string
            {
                if (m_State.m_PlayState != xlevel::level_state::play_state::Playing) return "Hand: only in Play";
                if (!m_pGameMgr) return "Hand: no world";
                auto& Ecs = xlioncore::Ecs(*m_pGameMgr);
                if (Op == "Release") { if (m_bCmdHand) Ecs.HandRelease(); const bool b = m_bCmdHand; m_bCmdHand = false; return b ? "Hand: released" : "Hand: nothing held"; }
                if (Op == "Pull") { if (!m_bCmdHand) return "Hand: nothing held (Grab first)"; Ecs.HandPull(A, 8.0f); return std::format("Hand: pulling toward {:.2f} {:.2f} {:.2f}", A.m_X, A.m_Y, A.m_Z); }
                float f = 0; const auto D = B.NormalizeSafeCopy();
                m_bCmdHand = Ecs.HandGrab(A, D * 200.0f, f);
                if (!m_bCmdHand) return "Hand: the ray hits no body to hold";
                const auto P = A + D * (f * 200.0f);
                return std::format("Hand: holding at {:.2f} {:.2f} {:.2f}", P.m_X, P.m_Y, P.m_Z);
            };
            m_CmdContext.m_SetPlayTool = [this](const std::string& Mode) -> std::string
            {
                const int i = Mode == "Game" ? 0 : Mode == "Cannon" ? 1 : Mode == "Hand" ? 2 : -1;
                if (i < 0) return "PlayTool: -Mode is Game, Cannon or Hand";
                m_PlayTool = i; HandRelease();
                return std::string("PlayTool: ") + play_tool_names_v[i];
            };
            m_CmdContext.m_PickRay = [this](const xmath::fvec3& Origin, const xmath::fvec3& Dir) -> std::string
            {
                if (!m_pRender) return "PickRay: this Level has no render module";
                const auto Hit = PickWithRoles(Origin, Dir, std::numeric_limits<float>::max());
                if (Hit != xecs::component::entity::invalid_entity_v)
                    for (auto& SceneGuid : m_State.m_OpenScenes)
                        if (auto* pScene = m_pGameMgr->m_SceneMgr.Find(SceneGuid))
                            if (auto It = pScene->m_RuntimeToLocal.find(Hit); It != pScene->m_RuntimeToLocal.end())
                            {
                                std::string Behind;     // (the hit and what is behind it, nearest first: what clicking again without moving cycles)
                                for (const auto E : PickBehind(Hit, Origin, Dir, std::numeric_limits<float>::max()))
                                    for (auto& G : m_State.m_OpenScenes) if (auto* pS = m_pGameMgr->m_SceneMgr.Find(G)) if (auto J = pS->m_RuntimeToLocal.find(E); J != pS->m_RuntimeToLocal.end()) Behind += (Behind.empty() ? "" : " ") + xscene::commands::FormatEntityId(J->second);
                                return std::format("PickRay: hit\nScene={}\nId={}\nBehind={}", xscene::commands::FormatSceneGuid(SceneGuid), xscene::commands::FormatEntityId(It->second), Behind);
                            }
                return "PickRay: nothing";
            };
            m_CmdContext.m_DescribeTextDraw = [this]() -> std::string
            {
                char Text[256];
                const int Length = m_pRender ? m_pRender->DescribeTextDraw(Text, static_cast<int>(sizeof(Text))) : -1;
                return Length < 0 ? std::string("DescribeTextDraw: this Level has no render module") : std::string(Text, static_cast<std::size_t>(Length));
            };
            m_CmdContext.m_DescribeScene = [this]() -> std::string
            {
                char Text[1024];
                const int Length = m_pRender ? m_pRender->DescribeScene(m_pGameMgr.get(), Text, static_cast<int>(sizeof(Text))) : -1;
                return Length < 0 ? std::string("DescribeScene: this Level has no render module") : std::string(Text, static_cast<std::size_t>(Length));
            };
            m_CmdContext.m_EditPost = [this](const std::string& Edit) -> std::string
            {
                if (!m_pRender) return "PostEdit: this Level has no render module";
                // A chain from a RenderGraph resource (render graph D3): the edit is made in its descriptor - all or nothing, as on the view
                // - and saved; its compile follows and the view takes the new chain from it (a reload keeps it). Queries stay on the view
                const bool bQuery = Edit == "describe" || Edit == "source" || Edit == "stages" || Edit.starts_with("insertable") || Edit == "view" || Edit.starts_with("view ");     // (view: the debug view, the view's own - never in the graph)
                char Source[32] = {};
                m_pRender->EditPost(m_pGameMgr.get(), "source", Source, static_cast<int>(sizeof(Source)));
                if (const std::uint64_t Inst = std::strtoull(Source, nullptr, 16); Inst && !bQuery)
                {
                    const auto Hex  = std::format("{:016X}", Inst);
                    const auto Path = std::filesystem::path(xresource_editor::g_LibMgr.m_ProjectPath) / "Descriptors" / "RenderGraph" / Hex.substr(14, 2) / Hex.substr(12, 2) / (Hex + ".desc") / "Descriptor.txt";
                    xrender_graph::descriptor D;
                    xproperty::settings::context Context;
                    if (std::filesystem::exists(Path))
                        if (auto Err = D.Serialize(true, Path.wstring(), Context); Err) return std::format("PostEdit: not applied - the RenderGraph {} does not read ({})", Hex, Err.getMessage());
                    if (Edit.starts_with("stage "))      // "stage <name> 0|1": a frame stage bypassed or back (the descriptor lists the ones off)
                    {
                        char Name[64] = {}; int On = 1;
                        if (xlionrender::Scan(Edit.c_str() + 6, "%63s %d", Name, &On) != 2) return "PostEdit: not applied - stage <name> 0|1";
                        if (!xlionrender::stage::Bypassable(Name)) return std::format("PostEdit: not applied - the stage '{}' cannot be bypassed (refl_ssr, refl_recon, ao, light_tiles)", Name);
                        std::erase_if(D.m_Stages, [&](const auto& S) { return S.m_Name == Name; });
                        if (!On) D.m_Stages.push_back({ Name, false });
                    }
                    else if (Edit.starts_with("param "))      // "param <name> <value>" a stage parameter set in the graph; "param <name>" unset
                    {
                        char Name[64] = {}; float Value = 0;
                        const int n = xlionrender::Scan(Edit.c_str() + 6, "%63s %f", Name, &Value);
                        if (n < 1) return "PostEdit: not applied - param <name> [value]";
                        if (!xlionrender::stage::Parameter(Name)) return std::format("PostEdit: not applied - '{}' is not a stage parameter (ao.radius, ao.thickness, refl.ssr_steps, refl.ssr_max_dist, refl.ssr_thickness)", Name);
                        std::erase_if(D.m_StageParams, [&](const auto& P) { return P.m_Name == Name; });
                        if (n == 2) D.m_StageParams.push_back({ Name, Value });
                    }
                    else
                    {
                        auto Desc = D.ToDesc();
                        std::string Message;
                        if (!xlionrender::post::Edit(Desc, Edit, Message)) return "PostEdit: not applied - " + Message;
                        D.FromDesc(Desc);
                    }
                    std::error_code Ec; std::filesystem::create_directories(Path.parent_path(), Ec);
                    if (auto Err = D.Serialize(false, Path.wstring(), Context); Err) return std::format("PostEdit: not applied - the RenderGraph {} was not written ({})", Hex, Err.getMessage());
                    // its compile, queued now (a descriptor written outside its editor is not seen by the file monitor): the library that has it
                    const xresource::full_guid Full{ { Inst }, xrender_graph::type_guid_v };
                    for (auto& Lib : xresource_editor::g_LibMgr.m_mLibraryDB)
                    {
                        bool bHas = false;
                        Lib.second->m_InfoByTypeDataBase.FindAsReadOnly(Full.m_Type, [&](const std::unique_ptr<xresource_editor::library_db::info_db>& pDB) { pDB->m_InfoDataBase.FindAsReadOnly(Full.m_Instance, [&](const xresource_editor::library_db::info_node&) { bHas = true; }); });
                        if (bHas) { (void)xresource_editor::g_LibMgr.RequestCompile(Lib.first, Full); break; }
                    }
                    return std::format("PostEdit: ok - saved in the RenderGraph {} (it compiles; the view follows)", Hex);
                }
                char Reply[8192];
                const bool bOk = m_pRender->EditPost(m_pGameMgr.get(), Edit.c_str(), Reply, static_cast<int>(sizeof(Reply)));
                return std::format("PostEdit: {}{}", bOk ? "" : "not applied - ", Reply);
            };
            m_CmdContext.m_DumpGI = [this](const std::string& Path) -> std::string
            {
                if (!m_pRender) return "DumpGI: this Level has no render module";
                const int n = m_pRender->DumpGI(m_pGameMgr.get(), Path.c_str());
                return n < 0 ? std::string("DumpGI: no GI, or the file could not be made") : std::format("DumpGI: ok\nSurfels={}", n);
            };
            m_CmdContext.m_DescribeRoleDraw = [this]() -> std::string
            {
                char Text[256];
                const int Length = m_pRender ? m_pRender->DescribeRoleDraw(Text, static_cast<int>(sizeof(Text))) : -1;
                return Length < 0 ? std::string("DescribeRoleDraw: this Level has no render module") : std::string(Text, static_cast<std::size_t>(Length));
            };
            m_CmdContext.m_AimCamera = [this](const xmath::fvec3& Target) noexcept { m_AimTarget = Target; m_bAimPending = true; };
            m_CmdContext.m_SetViewOption = [this](const std::string& Name, const std::string& Value) -> std::string
            {
                const bool bOn = Value == "1" || Value == "true";
                if      (Name == "PathTraced") m_ViewOptions.m_bPathTraced = bOn;
                else if (Name == "NoGI")       m_ViewOptions.m_bNoGI       = bOn;
                else if (Name == "GIDebug")    m_ViewOptions.m_GIDebug     = static_cast<std::int8_t>(std::atoi(Value.c_str()));
                else if (Name == "Grid")       m_bShowGrid = bOn;                                                   // the toolbar's Grid menu
                else if (Name == "GridFill")   m_Grid.m_FillAlpha = std::clamp(static_cast<float>(std::atof(Value.c_str())), 0.0f, 1.0f);
                else if (Name == "GridTolerance") m_Grid.m_Rise = std::clamp(static_cast<float>(std::atof(Value.c_str())), 0.0f, 1.0f);       // metres
                else if (Name == "GridOutline") m_Grid.m_LineHalo = std::clamp(static_cast<float>(std::atof(Value.c_str())), 0.0f, 1.0f);
                else if (Name == "GridAdaptive") m_Grid.m_bAdaptiveLines = bOn;
                else if (Name == "GridContrast") m_Grid.m_LineContrast = std::clamp(static_cast<float>(std::atof(Value.c_str())), -0.5f, 0.5f);

                else if (Name == "Reset")      { m_ViewOptions = {}; m_bShowGrid = true; m_Grid.m_FillAlpha = xeditor_tools::grid{}.m_FillAlpha; m_Grid.m_Rise = xeditor_tools::grid{}.m_Rise; m_Grid.m_LineHalo = xeditor_tools::grid{}.m_LineHalo; m_Grid.m_bAdaptiveLines = xeditor_tools::grid{}.m_bAdaptiveLines; m_Grid.m_LineContrast = xeditor_tools::grid{}.m_LineContrast; }
                else return std::format("SetViewOption: no option '{}' (PathTraced, NoGI, GIDebug, Grid, GridFill, GridTolerance, GridOutline, GridAdaptive, GridContrast, Reset)", Name);
                return std::format("SetViewOption: {} = {}", Name, Value);
            };
            m_CmdContext.m_DescribeText = [this](std::uint64_t Entity) -> std::string
            {
                char Text[1024];
                const int Length = m_pRender ? m_pRender->DescribeText(m_pGameMgr.get(), Entity, Text, static_cast<int>(sizeof(Text))) : -1;
                return Length < 0 ? std::string("DescribeText: the entity has no Text") : std::string(Text, static_cast<std::size_t>(Length));
            };
            m_GamePlugin.m_Display.m_SourceOf = xlevel::TypeSourceOf(m_GamePlugin);
            m_CmdContext.m_pDisplay    = &m_GamePlugin.m_Display;
            if (auto* pLogs = xlog::hub::current())          // LogVerify on a build problem: build again (an up-to-date module is answered at once; the evidence decides what it verifies)
                pLogs->SetRecheck("game.build", [](const xlog::problem&) -> std::string
                {
                    if (!xlevel::g_pGamePlugin) return "this build has no game module";
                    if (xlevel::g_pGamePlugin->m_bBuilding) return "a build is already running; its result will say";
                    xlevel::StartGameReload(*xlevel::g_pGamePlugin);
                    return {};
                });

            // Registration: lets xlevel::TryGateLevelMutation (the write-lock gate wired as EditorHost.m_OnBeforeEdit) and the
            // commands that act on "the Level the user is working on" reach this editor. The newest real Level becomes the
            // active one; the stand-in editor (no Level) only serves until there is one.
            m_CmdContext.m_pToolEditor = &m_ToolEditor;
            m_CmdContext.m_pScaleReference = &m_ScaleRefs;
            m_CmdContext.m_EndGizmoDrag = [this]() noexcept { CommitGizmoDrag(); };
            m_CmdContext.m_pGame       = &m_Game;
            m_CmdContext.m_ReleaseWorld = [this]() noexcept { m_pEcs->DestroyWorld(); };
            m_CmdContext.m_RestoreWorld = [this]() noexcept { CreateWorld(); RegisterHostComponents(*m_pGameMgr); };
            g_LevelContexts.push_back(&m_CmdContext);
            if (g_pActiveLevelContext == nullptr || !m_LevelGuid.m_Instance.empty())
                SetActiveLevelContext(&m_CmdContext);
            if (auto* pHost = xeditor::host::current())
            {
                pHost->m_IdleWork.m_OnRun.Register<&xlevel::scene_sanity_scanner::Run>(m_SceneScanner);
                // A resource compiled again: this Level's copy of the engine core has its own resource manager (its renderer draws with it)
                if (auto* pUpdates = pHost->find<xeditor::resource_updates>()) pUpdates->m_OnUpdated.Register<&session::OnResourceUpdated>(*this);
            }

            if (m_pDevice)   // non-headless: same one-time toolbar-position persistence AppInit.h used to do
            {
                m_EditorToolbarHost.m_Items.push_back
                ({ "Scene", ximgui::toolbar::toolbar_host_edge::Top, ximgui::toolbar::axis::Horizontal
                 , ImVec2(kSceneToolbarWidth, kEditorToolbarHeight), ImVec2(32.0f, 450.0f), ImVec2(24.0f, 72.0f) });
                m_EditorToolbarHost.m_Items.push_back
                ({ "Camera", ximgui::toolbar::toolbar_host_edge::Top, ximgui::toolbar::axis::Horizontal
                 , ImVec2(190.0f, kEditorToolbarHeight), ImVec2(32.0f, 120.0f), ImVec2(24.0f, 100.0f) });
            }

            // A Level editor is for one Level: load it (and every Scene it owns) right away, and have the game module's
            // build check run once it is up, like the old double-click did.
            if (isPrefab())
            {
                // A Prefab Editor: the document is the prefab, opened as a scene of its own guid (xlevel_prefab_document.h).
                m_bOpenRequested = true;
                m_OpenError      = xlevel::OpenPrefabDocument(*m_pGameMgr, m_State, m_LevelGuid);
                if (!m_OpenError.empty()) xeditor::NotifyToast(std::format("Failed to open the prefab: {}", m_OpenError));
                xlevel::MarkDocumentClean(m_State, m_Undo);
                m_State.m_bPendingStartGameReloadAfterOpen = true;
            }
            else if (isScene())
            {
                // A Scene Editor: the document is the scene, opened by itself (xlevel_scene_document.h).
                m_bOpenRequested = true;
                m_OpenError      = xlevel::OpenSceneDocument(*m_pGameMgr, m_State, m_LevelGuid);
                if (!m_OpenError.empty()) xeditor::NotifyToast(std::format("Failed to open the scene: {}", m_OpenError));
                xlevel::MarkDocumentClean(m_State, m_Undo);
                m_State.m_bPendingStartGameReloadAfterOpen = true;
            }
            else if (!m_LevelGuid.m_Instance.empty())
            {
                m_bOpenRequested = true;
                xlevel::OpenLevel(*m_pGameMgr, m_State, m_LevelGuid);
                xlevel::MarkDocumentClean(m_State, m_Undo);
                m_State.m_bPendingStartGameReloadAfterOpen = true;
            }

            // The toolbar position is saved in the ImGui .ini under a handler named after the Level: one per editor, removed again
            // in the destructor (it points at this editor). Only an editor that holds its document gets one. An editor whose open
            // failed is dropped at the start of the next frame (DropClosed), and until then it is not found by guid (getGuid() reads
            // the loaded Level), so a second open of the same Level in that window made a second editor whose handler had the same
            // name: ImGui asserts on that (AddSettingsHandler, duplicate TypeName). The stand-in editor (no Level) is never drawn.
            if (m_pDevice && ImGui::GetCurrentContext() && (m_State.HasDocument() || !m_State.m_OpenScenes.empty()))
            {
                std::snprintf(m_ToolbarHandlerName, sizeof(m_ToolbarHandlerName), "LevelEditorToolbar%016llX", static_cast<unsigned long long>(m_LevelGuid.m_Instance.m_Value));
                if (ImGui::FindSettingsHandler(m_ToolbarHandlerName) == nullptr)
                {
                    ximgui::toolbar::RegisterSettingsHandler(m_EditorToolbarHost, m_ToolbarHandlerName);
                    m_bToolbarHandler = true;
                }
                else
                {
                    // Another live editor already has this name (it can not be the same Level: that one is found by guid and focused);
                    // this one does not persist its toolbar rather than take the other's entry.
                    std::fprintf(stderr, "xlevel: settings handler %s already registered - this editor's toolbar position is not saved\n", m_ToolbarHandlerName);
                }
            }

            // The shell builds the commands that are addressed to this editor by name (Name\Command) and keeps them in
            // m_ShellCommands, which goes away before anything they refer to.
            if (g_OnSessionCreated) g_OnSessionCreated(*this);
        }

        ~session() noexcept override
        {
            XPROFILE_SCOPE("Level close: the session");
            m_ShellCommands.reset();   // the commands registered on m_Undo go first

            // A closing editor gives back whatever it held: its Scene/Level write locks.
            if (auto* pHost = xeditor::host::current())
            {
                pHost->m_IdleWork.m_OnRun.RemoveDelegates(&m_SceneScanner);
                if (auto* pUpdates = pHost->find<xeditor::resource_updates>()) pUpdates->m_OnUpdated.RemoveDelegates(this);
                if (auto* pMe = xlevel::FindHostSession(m_Undo))
                    std::erase_if(pHost->m_WriteLocks, [&](const xeditor::host::write_lock& L) noexcept { return L.pWriter == pMe; });
            }

            m_GamePlugin.m_Events.m_OnCollectRequiredComponents.RemoveDelegates(this);
            m_GamePlugin.m_Events.m_OnBeforeReload.RemoveDelegates(this);
            m_GamePlugin.m_Events.m_OnAfterReload.RemoveDelegates(this);

            std::erase(g_LevelContexts, &m_CmdContext);
            if (g_pActiveLevelContext == &m_CmdContext)
            {
                level_context* pNewest = nullptr;
                for (auto* pCtx : g_LevelContexts) pNewest = pCtx;   // the newest one left (the stand-in if that is all there is)
                SetActiveLevelContext(pNewest);
            }

            if (m_bToolbarHandler && ImGui::GetCurrentContext()) ImGui::RemoveSettingsHandler(m_ToolbarHandlerName);

            // The Inspector holds the property values of the selected entity, and those carry type functions that live in the copies of the core and the render module and in the Game.dll that
            // are unloaded below: destroyed after them (with the member) they call into an unmapped DLL - the crash when the editor is closed with an entity selected.
            m_EntityInspector.clear();

            m_pEcs->SetPrefabSaveRedirect(nullptr);        // the core keeps the pointer for the worlds it makes: not one into an editor that is going
            { XPROFILE_SCOPE("Level close: destroy the world"); m_pEcs->DestroyWorld(); }
            xlevel::ReleasePrefabSnapshots(m_State);
            if (m_State.isSceneEditor()) xlevel::ErasePrefabGameOverride(m_State.m_CurrentScene.m_Instance.m_Value);
            if (m_State.isPrefabEditor()) xlevel::ErasePrefabGameOverride(m_State.m_CurrentPrefab.m_Instance.m_Value);        // (Edit in Context: the Game of the Level was this editor's only while it was open)
            m_Grid.Release();

            // The game module goes after the world (its systems live in it) and before the copy of the core it is bound to. A build still running is stopped rather than waited for.
            if (m_GamePlugin.m_bBuilding)
            {
                m_GamePlugin.CancelBuild();                       // only this Level's build: the others go on
                if (m_GamePlugin.m_BuildFuture.valid()) m_GamePlugin.m_BuildFuture.wait();
                m_GamePlugin.m_bBuilding = false;
            }
            { XPROFILE_SCOPE("Level close: unload Game.dll"); xlevel::UnloadGamePlugin(m_GamePlugin); }
        }

        xeditor::IDocument& getDocument() noexcept override { return m_Document; }
        // What the editor menu asks of a Level editor: its unsaved changes are the Level's, its save is the toolbar's, and its close is the one that asks (save-before-close) when a Level is open.
        bool                HasPendingChanges() noexcept override { return xlevel::HasUnsavedDocumentChanges(m_State, m_Undo); }
        std::string         DisplayName()       noexcept override { return m_State.isSceneEditor() ? xeditor::ResolveResourceDisplayName(xresource::full_guid{ m_State.m_CurrentScene.m_Instance, xecs::scene::type_guid_v }, "Scene") : m_State.isPrefabEditor() ? xeditor::ResolveResourceDisplayName(xlevel::PrefabResourceGuid(m_State), "Prefab") : xeditor::ResolveResourceDisplayName(m_State.m_CurrentLevel, "Level"); }
        void                SaveChanges()       noexcept override { m_Actions.Save(); }
        void                RequestClose()      noexcept override
        {
            xlevel::RequestCloseLevel(*m_pGameMgr, m_State, m_Undo);
            m_State.m_bLevelEditorOpen = m_State.m_bAwaitingSaveBeforeClose || m_State.HasDocument() || !m_State.m_OpenScenes.empty();
        }
        xundo::system&      getUndo()     noexcept override { return m_Undo; }
        bool                isLoaded()  const noexcept override { return true; }   // a Level tool is always "loaded" - it may simply have nothing open yet

        // Old files' material data (a MeshMaterial, the Mesh's deprecated Materials list): each Mesh of an open scene that the last render found with it is moved into the Mesh's own
        // slots once its materials are loaded (the render module does it: UpgradeOldMaterials), its MeshMaterial removed and the entity marked changed, so the next save writes it
        // the new way. Not undoable (like UpgradeProject); not while playing, nor in a Level that cannot be written.
        void UpgradeOldMaterials() noexcept
        {
            if (!m_pRender || m_State.isPlaying() || !m_bLevelWritable) return;
            std::array<std::uint64_t, 64> Old;
            const int n = std::min(m_pRender->OldMaterials(m_pGameMgr.get(), Old.data(), static_cast<int>(Old.size())), static_cast<int>(Old.size()));
            if (n <= 0) return;
            auto& Ecs = xlioncore::Ecs(*m_pGameMgr);
            std::vector<const xecs::component::type::info*> Types;
            Ecs.ListComponentTypes(Types);
            const auto It = std::ranges::find_if(Types, [](const xecs::component::type::info* p) { return p->m_pName && std::string_view(p->m_pName) == "MeshMaterial"; });
            for (int i = 0; i < n; ++i)
                for (auto& SceneGuid : m_State.m_OpenScenes)
                {
                    auto* pScene = m_pGameMgr->m_SceneMgr.Find(SceneGuid);
                    if (!pScene) continue;
                    const auto L = pScene->m_RuntimeToLocal.find(Old[i]);
                    if (L == pScene->m_RuntimeToLocal.end()) continue;
                    const auto Id = L->second;
                    if (m_pRender->UpgradeOldMaterials(m_pGameMgr.get(), Old[i]))
                    {
                        if (It != Types.end() && Ecs.HasComponent(pScene->m_LocalToRuntime[Id], (*It)->m_Guid))
                        {
                            const std::array Remove{ (*It)->m_Guid };
                            xscene::commands::MigrateEntityComponentGuids(m_CmdContext, SceneGuid, Id, {}, Remove);
                        }
                        else m_pGameMgr->m_SceneMgr.MarkEntityDirty(SceneGuid, Id);
                    }
                    break;
                }
        }

        // A drag of the gizmo ends: one undo entry for the whole drag, and none at all for a click that did not change anything. On the release of the mouse, and before a live update
        // of prefab instances (the entity under the gizmo may be made again: what the drag did so far is a step of its own, a drag that goes on is the next one).
        void CommitGizmoDrag() noexcept
        {
            if (!m_bGizmoWasUsing) return;
            m_bGizmoWasUsing = false;
            auto* pXform = xscene::commands::ResolveTransform(m_CmdContext, m_State.m_SelectedEntityScene, m_State.m_SelectedEntityId);
            if (pXform == nullptr) return;
            const char* pCmd = m_SceneTool == 1 ? "Translate" : m_SceneTool == 2 ? "Rotate" : "Scale";
            const auto Before = m_SceneTool == 1 ? xscene::commands::PackBlob(m_GizmoBeforePosition)
                              : m_SceneTool == 2 ? xscene::commands::PackBlob(m_GizmoBeforeRotation)
                              :                    xscene::commands::PackBlob(m_GizmoBeforeScale);
            const auto After  = m_SceneTool == 1 ? xscene::commands::PackBlob(pXform->m_Position)
                              : m_SceneTool == 2 ? xscene::commands::PackBlob(pXform->m_Rotation)
                              :                    xscene::commands::PackBlob(pXform->m_Scale);
            if (Before != After)
                xeditor::Run(m_Undo, std::format("{} -Scene {} -Id {} -Before {} -After {}", pCmd
                    , xscene::commands::FormatSceneGuid(m_State.m_SelectedEntityScene)
                    , xscene::commands::FormatEntityId(m_State.m_SelectedEntityId), Before, After));
        }

        // ---- World lifecycle (ported from LevelEditor_AppWorld.h's app:: methods) ----
        // The host's systems and then the game module's. A module that crashes while registering must not take the editor down: its half
        // built world is abandoned and replaced by one with the host's systems only (the module is flagged crashed, so it is skipped).
        void RegisterWorldSystems() noexcept
        {
            RegisterHostSystems(*m_pGameMgr);
            if (xlevel::RegisterGamePluginSystems(*m_pGameMgr, m_GamePlugin)) return;

            xeditor::NotifyToast(m_GamePlugin.m_LastStatus);
            m_pEcs->AbandonWorld();
            m_pEcs->CreateWorld();
            RegisterHostSystems(*m_pGameMgr);
        }

        void CreateWorld() noexcept
        {
            m_pEcs->CreateWorld();
            RegisterWorldSystems();

            m_pGameMgr->m_SceneMgr.m_ProjectPath  = m_ProjectPath;
            m_pGameMgr->m_SceneMgr.m_pModuleOfComponent = &xlevel::ResolveComponentModule;      // a scene's ComponentDeps.txt names the module of each component
            m_pGameMgr->m_SceneMgr.m_pModuleOfComponentUser = &m_GamePlugin;                    // of this Level's game module
            m_pGameMgr->m_LevelMgr.m_ProjectPath  = m_ProjectPath;
            m_pGameMgr->m_PrefabMgr.m_ProjectPath = m_ProjectPath;
            m_pGameMgr->m_SystemMgr.m_ProjectPath = m_ProjectPath;
            if (auto Err = m_pGameMgr->m_SystemMgr.Load(); Err)
                xeditor::NotifyToast(std::format("Failed to load System Registry order: {}", Err.getMessage()));
        }

        void RestoreWorld(xlevel::persist_mode PersistMode) noexcept
        {
            m_State.m_SelectedEntity        = {};
            m_State.m_bEntityInspectorDirty = true;

            if (PersistMode == xlevel::persist_mode::RawSnapshotBridge)
            {
                const bool bRead = xlevel::LoadSnapshot(*m_pGameMgr, xlevel::GetReloadBridgeSnapshotPath(m_LevelGuid.m_Instance.m_Value), &m_GamePlugin);
                xlevel::ReattachOpenScenes(*m_pGameMgr, std::move(m_ReloadCapture));
                if (!m_State.m_CurrentLevel.empty())
                    xlioncore::Ecs(*m_pGameMgr).LoadLevel(m_State.m_CurrentLevel);

                // The bridge trusts the snapshot to bring every entity back at the same slot. When it did not, the scenes name entities the new world never made:
                // everything that walks them would read nothing. Say so and rebuild the world from the saved level instead (what was unsaved is lost, the editor is not).
                // A snapshot that was not read to its end is that too, even when every entity it names happens to be there: what comes after the point it stopped at (the
                // components of other archetypes, the children and prefab links in them) is not.
                const auto Unknown = xlevel::CountUnknownOpenEntities(*m_pGameMgr, m_State.m_OpenScenes);
                if (Unknown || !bRead)
                {
                    const std::string What = Unknown ? std::format("did not bring {} entities back", Unknown) : std::string("could not read the snapshot of the world back to its end");
                    if (auto* pLogs = xlog::hub::current())
                    {
                        xlog::event E;
                        E.m_Producer = "xlion.reload"; E.m_Origin = { xlog::origin::type::Editor, "level", 0 };
                        E.m_Severity = xlog::severity::Error; E.m_Kind = xlog::kind::Diagnostic; E.m_Channel = "game.module";
                        E.m_Code = "GAME.MODULE.RELOAD_STATE_LOST";
                        xlog::SetMessage(E, std::format("The reload {}; the Level was reopened from its last save", What));
                        pLogs->Emit(std::move(E));
                    }
                    LogGamePlugin(std::format("Game.dll: the reload {} - reopening the Level from its last save", What));
                    const auto Level = m_State.m_CurrentLevel;
                    m_pEcs->DestroyWorld();
                    CreateWorld();
                    xlioncore::Ecs(*m_pGameMgr).EnableBuilders(m_State.isPlaying());
                    if (!Level.empty())
                        xlevel::OpenLevel(*m_pGameMgr, m_State, xresource::full_guid{ Level.m_Instance, Level.m_Type });
                    else if (m_State.isSceneEditor())
                    {
                        if (auto Why = xlevel::OpenSceneDocument(*m_pGameMgr, m_State, xresource::full_guid{ m_State.m_CurrentScene.m_Instance, xecs::scene::type_guid_v }); !Why.empty()) xeditor::NotifyToast(std::format("Failed to reopen the scene: {}", Why));
                    }
                    else if (m_State.isPrefabEditor())
                        if (auto Why = xlevel::OpenPrefabDocument(*m_pGameMgr, m_State, xlevel::PrefabResourceGuid(m_State)); !Why.empty()) xeditor::NotifyToast(std::format("Failed to reopen the prefab: {}", Why));
                }
            }
            else if (!m_State.m_CurrentLevel.empty())
            {
                xlevel::OpenLevel(*m_pGameMgr, m_State, xresource::full_guid{ m_State.m_CurrentLevel.m_Instance, m_State.m_CurrentLevel.m_Type });
            }
            else if (m_State.isSceneEditor())
            {
                if (auto Why = xlevel::OpenSceneDocument(*m_pGameMgr, m_State, xresource::full_guid{ m_State.m_CurrentScene.m_Instance, xecs::scene::type_guid_v }); !Why.empty()) xeditor::NotifyToast(std::format("Failed to reopen the scene: {}", Why));
            }
            else if (m_State.isPrefabEditor())
            {
                // The prefab as it was saved (Play saved it first), and the scenes it is tested against, in a world of their own again
                if (auto Why = xlevel::OpenPrefabDocument(*m_pGameMgr, m_State, xlevel::PrefabResourceGuid(m_State)); !Why.empty()) xeditor::NotifyToast(std::format("Failed to reopen the prefab: {}", Why));
            }

            if (!m_LevelGuid.m_Instance.empty())   // the stand-in editor has no world worth reporting
                xlevel::LogWorldEntityCount(*m_pGameMgr, PersistMode == xlevel::persist_mode::RawSnapshotBridge ? "Vn restore" : "V1/disk restore");

            if (m_State.m_SelectedEntityId != xecs::scene::invalid_permanent_id_v)
            {
                if (auto* pScene = m_pGameMgr->m_SceneMgr.Find(m_State.m_SelectedEntityScene))
                {
                    if (auto It = pScene->m_LocalToRuntime.find(m_State.m_SelectedEntityId); It != pScene->m_LocalToRuntime.end())
                        m_State.m_SelectedEntity = It->second;
                    else
                        m_State.m_SelectedEntityId = xecs::scene::invalid_permanent_id_v;
                }
                else
                {
                    m_State.m_SelectedEntityId = xecs::scene::invalid_permanent_id_v;
                }
            }
        }

        void CollectRequiredComponents(std::vector<xecs::scene::component_dependency>& Out) noexcept
        {
            for (auto& SceneGuid : m_State.m_OpenScenes)
                for (auto& Dep : xecs::scene::LoadSceneComponentDependencies(m_ProjectPath, SceneGuid))
                    Out.push_back(Dep);
            for (auto& SceneGuid : m_State.m_ContextScenes)
                for (auto& Dep : xecs::scene::LoadSceneComponentDependencies(m_ProjectPath, SceneGuid))
                    Out.push_back(Dep);
        }

        void BeforeReload() noexcept
        {
            // The Inspector keeps the property values of the selected entity, and those carry the type functions of the components'
            // property tables - including the ones that live in the Game.dll about to be unloaded. Destroying them afterwards calls
            // into an unmapped DLL (the crash of "select an entity, then the game rebuilds"), so they go now and are rebuilt for the new DLL.
            m_EntityInspector.clear();
            m_State.m_bEntityInspectorDirty = true;

            m_ReloadCapture = xlevel::CaptureOpenScenes(*m_pGameMgr, m_State);
            xlevel::SaveSnapshot(*m_pGameMgr, xlevel::GetReloadBridgeSnapshotPath(m_LevelGuid.m_Instance.m_Value));
            m_pEcs->DestroyWorld();
        }

        void AfterReload() noexcept
        {
            CreateWorld();
            xlioncore::Ecs(*m_pGameMgr).EnableBuilders(m_State.isPlaying());
            RestoreWorld(xlevel::persist_mode::RawSnapshotBridge);
        }

        // The Stop button's own handler - see xlevel_play_session.h's own comment on V1/Vn for why Stop always
        // reloads from the last real disk save (V1), never a mid-play Vn bridge snapshot.
        void StopPlay(const std::vector<std::string>& KeepCommands) noexcept
        {
            m_Undo.JumpTo(m_State.m_PlayHistoryBoundary);

            m_pEcs->StopPlay();
            m_pEcs->DestroyWorld();
            CreateWorld();
            RestoreWorld(xlevel::persist_mode::RestoreFromV1);

            m_Undo.TruncateRedoBranch();
            if (const auto Surviving = xlevel::FilterSurvivingTargets(*m_pGameMgr, KeepCommands); !Surviving.empty())
            {
                [[maybe_unused]] const bool bAllApplied = xeditor::RunGroup(m_Undo, "Keep Play Mode Changes", Surviving);
            }

            m_State.m_PlayState = xlevel::level_state::play_state::Stopped;
        }

        // The host's action context (keys, hints), if it provides one.
        ximgui::actions::context* ActionContext() const noexcept
        {
            auto* pHost = xeditor::host::current();
            return pHost ? pHost->find<ximgui::actions::context>() : nullptr;
        }

        // The world box of the primary selection (a Mesh's geometry bounds placed by the entity, a primitive's box), if it has one
        bool SelectionBox(xmath::fvec3& Center, xmath::fquat& Rotation, xmath::fvec3& Half) noexcept
        {
            if (!m_pRender || m_State.m_SelectedEntityId == xecs::scene::invalid_permanent_id_v) return false;
            return m_pRender->EntityBox(m_pGameMgr.get(), m_State.m_SelectedEntity.m_Value, Center, Rotation, Half);
        }

        // The camera frames the selection (its box's sphere) and looks at its center; with nothing to frame the request is dropped
        // (the camera's F still switches Fly and Orbit). The distance is the framing of every editor's orbit camera: ReframeOrbitCamera
        void FrameSelection() noexcept
        {
            xmath::fvec3 Center, Half; xmath::fquat Rotation;
            if (!SelectionBox(Center, Rotation, Half)) { m_Camera.m_bReframe = false; return; }
            m_Camera.m_Center = Center;
            m_Camera.m_Radius = std::max(Half.Length() * 1.3f, 0.05f);
        }

        // The outline of the selection's box in the viewport: its 12 edges, over the scene (a mesh has no outline pass of the primitives' kind)
        void DrawSelectionBox(const ImVec2& Min, const ImVec2& Size) noexcept
        {
            xmath::fvec3 Center, Half; xmath::fquat Rotation;
            if (!SelectionBox(Center, Rotation, Half)) return;
            xmath::fvec3 Corner[8]; ImVec2 Pt[8]; bool bOk[8];
            const xmath::fmat4 W2C = m_Camera.m_View.getW2C();
            for (int i = 0; i < 8; ++i)
            {
                const xmath::fvec3 L{ (i & 1 ? 1.0f : -1.0f) * Half.m_X, (i & 2 ? 1.0f : -1.0f) * Half.m_Y, (i & 4 ? 1.0f : -1.0f) * Half.m_Z };
                Corner[i] = Center + Rotation.RotateVector(L);
                const xmath::fvec4 C = W2C * xmath::fvec4(Corner[i], 1.0f);
                bOk[i] = C.m_W > 1.0e-4f;
                if (bOk[i]) Pt[i] = ImVec2(Min.x + (C.m_X / C.m_W * 0.5f + 0.5f) * Size.x, Min.y + (C.m_Y / C.m_W * 0.5f + 0.5f) * Size.y);
            }
            auto* pDraw = ImGui::GetWindowDrawList();
            pDraw->PushClipRect(Min, ImVec2(Min.x + Size.x, Min.y + Size.y), true);
            const ImU32 Col = IM_COL32(255, 170, 40, 235);
            for (int i = 0; i < 8; ++i)
                for (int b = 0; b < 3; ++b)
                {
                    const int j = i ^ (1 << b);
                    if (j > i && bOk[i] && bOk[j]) pDraw->AddLine(Pt[i], Pt[j], Col, 1.5f);
                }
            pDraw->PopClipRect();
        }

        // Q/W/E/R and their toolbar buttons: while a viewport tool is editing they drive ITS mode (Move/Rotate/Resize, Q ends
        // it); otherwise they pick the scene tool.
        void SetSceneTool(int ToolIndex) noexcept
        {
            if (ToolIndex == 4) { m_Camera.m_bReframe = true; FrameSelection(); return; }        // "Frame selected" is an action: the tool stays as it is
            if (m_ToolEditor.isActive() && ToolIndex <= 3) m_ToolEditor.SetToolIndex(ToolIndex);
            else                                           m_SceneTool = ToolIndex;
        }

        // After a toolbar button: the action's hint (name, live key, why not) in place of a hand-written tooltip.
        void ActionHint(std::string_view SubPath, const char* pFallback) noexcept
        {
            auto* pCtx = ActionContext();
            const auto* pA = pCtx ? pCtx->Find(*xproperty::getObject(m_Actions), SubPath) : nullptr;
            if (pA) pCtx->Hint(*pA, &m_Actions);
            else if (ImGui::IsItemHovered()) { xeditor::hint::Text("%s", pFallback); }
        }

        // ---- Menu bar + the "Editor"/"Scene" toolbars (ported from LevelEditor_AppToolbars.h) ----
        // The top bar of the window: the same one every other editor has (xeditor::RenderEditorToolbar): Undo / Redo / Save on the left, and in the
        // middle - where the others have Compile + Feedback - Play and Step. No File menu: Save is here and on Ctrl+S, the Asset Browser is the drawer
        // (Space), closing the Level is the tab's close button.
        // The Game this Level runs under, from files: refreshed now and then, never every frame.
        xlevel::level_game_status m_GameStatus;
        double                    m_NextGameStatus = 0.0;
        void RefreshGameStatus() noexcept
        {
            if (const double Now = ImGui::GetTime(); Now >= m_NextGameStatus)
            {
                m_NextGameStatus = Now + 1.0;
                std::vector<std::uint64_t> Scenes;
                for (auto& S : m_State.m_OpenScenes) Scenes.push_back(S.m_Instance.m_Value);
                for (auto& S : m_State.m_ContextScenes) Scenes.push_back(S.m_Instance.m_Value);
                m_GameStatus = m_State.isSceneEditor() ? xlevel::StatusOfSceneGame(m_State.m_CurrentScene.m_Instance.m_Value)
                                                        : m_State.isPrefabEditor() ? xlevel::StatusOfPrefabGame(m_State.m_CurrentPrefab.m_Instance.m_Value, Scenes)
                                                        : xlevel::StatusOfLevelGame(m_State.m_CurrentLevel.m_Instance.m_Value, Scenes);
                m_State.m_WhyNotPlay = m_GameStatus.m_Issue;
            }
            if (m_State.m_ContextEdit.m_bActive) m_State.m_WhyNotPlay = xlevel::kWhyNotPlayInContext;
        }

        static void CenterPlay(void* pUser) noexcept
        {
            auto& Self = *static_cast<session*>(pUser);
            Self.RefreshGameStatus();
            const std::string GameLabel = "Game: " + Self.m_GameStatus.m_Name;
            const float GameWidth = ImGui::CalcTextSize(GameLabel.c_str()).x;
            if (Self.m_GamePlugin.m_bBuilding)
            {
                ImGui::SameLine(ImGui::GetWindowWidth() - 250.0f - GameWidth - 20.0f);
                ImGui::TextDisabled("Game.dll: building...");
            }
            // The Game this Level runs under, at the right of the bar; red when it cannot run its scenes (the hint says why).
            ImGui::SameLine(ImGui::GetWindowWidth() - GameWidth - 16.0f);
            if (Self.m_GameStatus.m_Issue.empty()) ImGui::TextDisabled("%s", GameLabel.c_str());
            else ImGui::TextColored(ImVec4(0.90f, 0.45f, 0.42f, 1.0f), "%s", GameLabel.c_str());
            if (ImGui::IsItemHovered())
            {
                const std::string Body = Self.m_GameStatus.m_Issue.empty()
                    ? (Self.m_State.isPrefabEditor()
                        ? std::string(Self.m_GameStatus.m_bNamed ? "The Game this prefab plays with: its systems run the prefab and the scenes brought in with it." : "This prefab names no Game: it has no scripts, components or systems of any module when it plays. Give it one: right-click the prefab in the tree, Game, or SetPrefabGame.")
                        : std::string(Self.m_GameStatus.m_bNamed ? "The Game this Level names: its systems run the Level's scenes." : "This Level names no Game: it has no scripts, components or systems of any module. Give it one: select the Level in the Level Tree and drag a Game onto its Game, or SetLevelGame."))
                    : Self.m_GameStatus.m_Issue;
                xeditor::hint::Draw({ .m_Topic = "Game", .m_Body = Body });
            }
            xlevel::RenderPlayTransport(Self.m_CmdContext, { ImVec2(30.0f, 0.0f), true, true });
        }

        void RenderParentEditorToolbar() noexcept
        {
            xeditor::toolbar_model Bar{};
            Bar.m_pUndo             = &m_Undo;
            Bar.m_bUndoRedoEnabled  = !m_State.isPlaying();
            Bar.m_bDirty            = m_Actions.WhyNoSave() == nullptr;
            Bar.m_bCanCompile       = false;
            Bar.m_pUser             = this;
            Bar.m_OnSave            = [](void* p) noexcept { static_cast<session*>(p)->m_Actions.Save(); };
            Bar.m_OnUndo            = [](void* p) noexcept { static_cast<session*>(p)->m_Actions.Undo(); };
            Bar.m_OnRedo            = [](void* p) noexcept { static_cast<session*>(p)->m_Actions.Redo(); };
            Bar.m_OnHint            = [](void* p, const char* pAction) noexcept { static_cast<session*>(p)->ActionHint(pAction, pAction); };
            Bar.m_OnCenter          = &session::CenterPlay;
            Bar.m_pEditor           = this;
            Bar.m_pDevice           = m_pDevice;
            Bar.m_IconType          = isScene() ? xecs::scene::type_guid_v : isPrefab() ? xecs::prefab::type_guid_v : xecs::level::type_guid_v;
            xeditor::RenderEditorToolbar(Bar);
        }

        void RenderEditorToolbar(const char* Name, ximgui::toolbar::axis Axis) noexcept
        {
            if (std::string_view(Name) == "Camera") { xeditor::camera_toolbar::CameraButtons(m_Camera.m_State, Axis); return; }
            const bool bHorizontal = Axis == ximgui::toolbar::axis::Horizontal;
            const float ButtonHeight = bHorizontal ? kEditorToolbarHeight - 4.0f : 28.0f;
            if (auto* pCtx = ActionContext(); pCtx && pCtx->DrawToolbar(Name, !bHorizontal)) return;     // the user's own layout of this toolbar (keymap file)
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(kEditorToolbarItemSpacing, ImGui::GetStyle().ItemSpacing.y));
            ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * kEditorToolbarFontScale);
            bool bFirstButton = true;

            auto ToolbarButton = [&](const char* LongLabel, const char* ShortLabel, bool bActive, bool bDisabled, auto&& OnClick, const char* pAction = nullptr)
            {
                if (bHorizontal && !bFirstButton) ImGui::SameLine();
                bFirstButton = false;
                if (bActive) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_Header]);
                ImGui::BeginDisabled(bDisabled);
                if (ImGui::Button(bHorizontal ? LongLabel : ShortLabel, bHorizontal ? ImVec2(52.0f, ButtonHeight) : ImVec2(32.0f, ButtonHeight))) OnClick();
                ImGui::EndDisabled();
                if (bActive) ImGui::PopStyleColor();
                if (pAction) ActionHint(pAction, LongLabel);
                else if (ImGui::IsItemHovered()) { xeditor::hint::Text("%s", LongLabel); }
            };
            auto ToolbarSeparator = [&]()
            {
                if (bHorizontal) { ImGui::SameLine(); ImGui::TextDisabled("|"); }
                else ImGui::Separator();
            };

            // (The old "Editor" toolbar row - Save / Undo / Redo / Assets / Play / Step / Hierarchy / Inspector / Systems - is gone: the
            // top bar is the same one every other editor has, see RenderParentEditorToolbar.)
            {
                auto SceneButton = [&](const char* Label, int ToolIndex, const char* Tooltip, const char* pAction = nullptr)
                {
                    if (bHorizontal && !bFirstButton) ImGui::SameLine();
                    bFirstButton = false;
                    // While a viewport tool is editing, W/E/R drive ITS mode (Move/Rotate/Resize) and Q ends it.
                    const bool bToolKey = m_ToolEditor.isActive() && ToolIndex <= 3;
                    const bool bActive  = bToolKey ? ToolIndex >= 1 && static_cast<int>(m_ToolEditor.m_Mode) == ToolIndex - 1
                                                   : m_SceneTool == ToolIndex;
                    if (bActive) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_Header]);
                    if (ImGui::Button(Label, ImVec2(32.0f, ButtonHeight))) SetSceneTool(ToolIndex);
                    if (bActive) ImGui::PopStyleColor();
                    if (pAction) ActionHint(pAction, Tooltip);
                    else if (ImGui::IsItemHovered()) { xeditor::hint::Text("%s", Tooltip); }
                };
                SceneButton("Q", 0, "Select tool", "Viewport/ToolSelect");
                SceneButton("W", 1, "Move tool",   "Viewport/ToolMove");
                SceneButton("E", 2, "Rotate tool", "Viewport/ToolRotate");
                SceneButton("R", 3, "Scale tool",  "Viewport/ToolScale");
                SceneButton("F", 4, "Frame selected");
                ToolbarSeparator();

                auto SceneToggle = [&](const char* LongLabel, const char* ShortLabel, bool& bValue)
                {
                    if (bHorizontal) ImGui::SameLine();
                    if (ImGui::Button(bHorizontal ? LongLabel : ShortLabel, bHorizontal ? ImVec2(58.0f, ButtonHeight) : ImVec2(32.0f, ButtonHeight))) bValue = !bValue;
                    if (ImGui::IsItemHovered()) { xeditor::hint::Text("%s", LongLabel); }
                };
                SceneToggle("Pivot", "P", m_bPivotCenter);
                SceneToggle("Local", "L", m_bLocalSpace);
                ToolbarSeparator();
                RenderGIMenu(bHorizontal, ButtonHeight);
                ToolbarSeparator();
                xeditor::mesh_budget::Buttons(m_MeshBudget, bHorizontal, ButtonHeight, static_cast<int>(m_NotDrawnBoxes.size()));
                xeditor::mesh_budget::CullButtons(m_MeshBudget, bHorizontal, ButtonHeight, m_CullStats.c_str());
                ToolbarSeparator();
                {   // the ground grid: shown or not, and how solid its grey is (0: only the lines - what is below the ground shows through).
                    // Only this view: nothing is saved, undo does not see it
                    if (bHorizontal) ImGui::SameLine();
                    if (ImGui::Button(bHorizontal ? "Grid" : "G", bHorizontal ? ImVec2(58.0f, ButtonHeight) : ImVec2(32.0f, ButtonHeight))) ImGui::OpenPopup("##LevelGridMenu");
                    if (ImGui::IsItemHovered()) { xeditor::hint::Text("The ground grid: show it, and how solid its grey is (0: only the lines, what is below shows)"); }
                    if (ImGui::BeginPopup("##LevelGridMenu"))
                    {
                        ImGui::Checkbox("Show grid", &m_bShowGrid);
                        ImGui::SetNextItemWidth(160.0f);
                        ImGui::SliderFloat("Fill", &m_Grid.m_FillAlpha, 0.0f, 1.0f, "%.2f");
                        if (ImGui::IsItemHovered()) { xeditor::hint::Text("1: solid grey; 0: only the lines, so you see what is below the ground"); }
                        float Cm = m_Grid.m_Rise * 100.0f;
                        ImGui::SetNextItemWidth(160.0f);
                        if (ImGui::SliderFloat("On the grid (cm)", &Cm, 0.0f, 10.0f, "%.1f")) m_Grid.m_Rise = Cm / 100.0f;
                        if (ImGui::IsItemHovered()) { xeditor::hint::Text("A surface this close to the ground plane counts as on it: the lines show on it, the grey hides under it"); }
                        ImGui::Checkbox("Lines always visible", &m_Grid.m_bAdaptiveLines);
                        if (ImGui::IsItemHovered()) { xeditor::hint::Text("The lines follow what is under them, a fixed step away from its colour, so they show on any surface (off: fixed grey lines)"); }
                        ImGui::BeginDisabled(!m_Grid.m_bAdaptiveLines);
                        ImGui::SetNextItemWidth(160.0f);
                        ImGui::SliderFloat("Line contrast", &m_Grid.m_LineContrast, -0.5f, 0.5f, "%.2f");
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { xeditor::hint::Text("How far the lines' colour is from what is under them: below 0 darker lines, above 0 lighter ones; near 0 subtle, 0.5 the most"); }
                        ImGui::EndDisabled();
                        ImGui::BeginDisabled(m_Grid.m_bAdaptiveLines);
                        ImGui::SetNextItemWidth(160.0f);
                        ImGui::SliderFloat("Line outline", &m_Grid.m_LineHalo, 0.0f, 1.0f, "%.2f");
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) { xeditor::hint::Text(m_Grid.m_bAdaptiveLines ? "Only for the fixed grey lines: turn 'Lines always visible' off to use it" : "A light outline around the dark lines: they stay visible on surfaces of any colour (0: none)"); }
                        ImGui::EndDisabled();
                        ImGui::EndPopup();
                    }
                }
                ToolbarSeparator();
                ToolbarButton("Human", "H", false, false, [&]     // a 1.8 m figure where the camera looks, to judge the scale (editor only: xlevel_scale_reference.h)
                {
                    m_ScaleRefs.Add();
                    if (m_State.m_SelectedEntityId != xecs::scene::invalid_permanent_id_v) xeditor::Run(m_Undo, "ClearSelection");
                });
            }

            ImGui::PopFont();
            ImGui::PopStyleVar();
        }

        // The toolbar's GI menu: what the viewport shows of the GI (view_options, on top of the Environment's settings). Only this view:
        // the Level is not changed, nothing is saved, undo does not see it
        void RenderGIMenu(bool bHorizontal, float ButtonHeight) noexcept
        {
            if (bHorizontal) ImGui::SameLine();
            if (m_CmdContext.m_EditPost && m_DebugImageCheck-- <= 0)      // (an image shown instead of the frame lights the button too: set from here or the console - read twice a second)
            {
                const auto R = m_CmdContext.m_EditPost("view");
                const auto At = R.find("showing: "), End = R.find('\n');
                m_DebugImageShown = At == std::string::npos || R.compare(At + 9, 9, "the frame") == 0 ? std::string() : R.substr(At + 9, End == std::string::npos ? std::string::npos : End - At - 9);
                m_DebugImageCheck = 30;
            }
            const bool bChanged = !(m_ViewOptions == xlionrender::view_options{}) || !m_DebugImageShown.empty();
            if (bChanged) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyle().Colors[ImGuiCol_Header]);
            const bool bPressed = ImGui::Button(bHorizontal ? "GI \xEE\x9C\x8D###GIView" : "G###GIView", bHorizontal ? ImVec2(52.0f, ButtonHeight) : ImVec2(32.0f, ButtonHeight));     // Segoe MDL2 ChevronDown
            if (bChanged) ImGui::PopStyleColor();
            const ImVec2 Min = ImGui::GetItemRectMin(), Max = ImGui::GetItemRectMax();
            if (ImGui::IsItemHovered()) { if (m_DebugImageShown.empty()) xeditor::hint::Text("GI view: what this viewport shows of the GI (only here: the Level's Environment is not changed)");
                                          else xeditor::hint::Text("Showing an image instead of the frame: %s (GI > Image > The frame: back)", m_DebugImageShown.c_str()); }
            if (bPressed)
            {
                ImGui::SetNextWindowPos(ImVec2(Min.x, Max.y));                  // under the button
                ImGui::OpenPopup("###GIViewPopup");
            }
            if (!ImGui::BeginPopup("###GIViewPopup")) return;
            struct item { std::int8_t m_Debug; const char* m_pName; const char* m_pHint; };
            static constexpr item Views[] =
            { { -1, "As the Environment says", "The Environment's GIDebug setting" }
            , {  0, "Final",                   "The lit image" }
            , {  1, "Surfels",                 "Every pixel in the color of the surfel it reads most (black: no surfel reaches it)" }
            , {  2, "Light",                   "The GI light alone: no textures, no direct light" }
            , {  4, "Surface color",           "The surface color the GI bounces (the material capture)" }
            , {  5, "Coverage",                "Which read lights each pixel: green its own surfels, blue the vertices', magenta none (no GI there)" }
            };
            for (const auto& V : Views)
            {
                if (ImGui::MenuItem(V.m_pName, nullptr, m_ViewOptions.m_GIDebug == V.m_Debug)) m_ViewOptions.m_GIDebug = V.m_Debug;
                if (ImGui::IsItemHovered()) xeditor::hint::Text("%s", V.m_pHint);
            }
            ImGui::Separator();
            const auto Toggle = [&](const char* pName, bool& bOff, const char* pHint)
            {
                bool bOn = !bOff;
                if (ImGui::MenuItem(pName, nullptr, &bOn)) bOff = !bOn;
                if (ImGui::IsItemHovered()) xeditor::hint::Text("%s", pHint);
            };
            Toggle("GI",             m_ViewOptions.m_bNoGI,       "Off: drawn without GI (on: as the Environment says)");
            Toggle("Per-pixel read", m_ViewOptions.m_bNoPerPixel, "Off: the vertex read only (on: as the Environment's GIPerPixel says)");
            Toggle("Visibility",     m_ViewOptions.m_bNoMoments,  "Off: the reads skip the depth-moment visibility test (on: as the Environment's GIMoments says)");
            ImGui::Separator();
            RenderDebugImageMenu();
            ImGui::Separator();
            if (ImGui::MenuItem("Reset", nullptr, false, bChanged)) m_ViewOptions = {};
            ImGui::EndPopup();
        }

        // The GI menu's "Image": one of the frame's images in place of the frame (the console's DebugView; the view's "view" edit)
        void RenderDebugImageMenu() noexcept
        {
            if (!m_CmdContext.m_EditPost) return;
            const std::string List = m_CmdContext.m_EditPost("view");      // "PostEdit: showing: <name|the frame>[ (why not)]" then an image a line
            std::vector<std::string> Lines;
            for (std::size_t b = 0; b <= List.size(); )
            {
                std::size_t e = List.find('\n', b); if (e == std::string::npos) e = List.size();
                Lines.emplace_back(List.substr(b, e - b)); b = e + 1;
            }
            if (Lines.empty()) return;
            const std::string_view Head = Lines[0];
            const auto At = Head.find("showing: ");
            const std::string Shown = At == std::string_view::npos ? std::string() : std::string(Head.substr(At + 9));
            const bool bOn = !Shown.starts_with("the frame");
            if (!ImGui::BeginMenu(bOn ? "Image (on)" : "Image")) { if (ImGui::IsItemHovered()) xeditor::hint::Text("One of the frame's images in place of the frame: %s", Shown.c_str()); return; }
            if (ImGui::MenuItem("The frame", nullptr, !bOn)) (void)m_CmdContext.m_EditPost("view off");
            ImGui::Separator();
            for (std::size_t i = 1; i < Lines.size(); ++i)
            {
                const auto& L = Lines[i];
                const bool bMade = L.find("  (not made)") == std::string::npos;
                const std::string Name = bMade ? L : L.substr(0, L.find("  (not made)"));
                if (ImGui::MenuItem(Name.c_str(), nullptr, bOn && Shown.substr(0, Shown.find(" (")) == Name, bMade)) (void)m_CmdContext.m_EditPost("view " + Name + " | " + m_DebugImageMode);
                if (!bMade && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) xeditor::hint::Text("Not made: its switch is off");
            }
            ImGui::Separator();
            for (const char* pMode : { "auto", "colour", "normal", "depth" })
                if (ImGui::MenuItem(pMode, nullptr, m_DebugImageMode == pMode))
                {
                    m_DebugImageMode = pMode;
                    if (bOn) { const auto Paren = Shown.find(" ("); (void)m_CmdContext.m_EditPost("view " + Shown.substr(0, Paren) + " | " + m_DebugImageMode); }
                }
            ImGui::EndMenu();
        }

        // What the viewport draws and picks with the roles of this session (a Prefab Editor with context scenes: the context is drawn first and faded, and never picked; the instance edited in context is
        // left out). With no context scene it is the plain Draw and Pick.
        void DrawWithRoles(xgpu::cmd_buffer& CmdBuffer, const xmath::fmat4& W2C, float W, float H, const std::array<float, 3>& Fade) noexcept
        {
            role_sets Sets;
            BuildRoleSets(*m_pGameMgr, m_State, Sets);
            if (Sets.m_Context.empty()) { m_pRender->Draw(m_pGameMgr.get(), CmdBuffer, W2C, W, H, xlionrender::view::SCENE); return; }
            m_pRender->DrawRoles(m_pGameMgr.get(), CmdBuffer, W2C, W, H, xlionrender::view::SCENE, Sets.Roles(Fade.data(), 0.65f));
        }
        // The entity First and those behind it along the ray, nearest first: each found by a ray pick that starts where the last one's box ends
        // (up to 8). Click again without moving cycles them (S1b). ponytail: box exits, not mesh exits - an entity inside another's box is
        // skipped; a per-hit list from the renderer if that is ever seen
        std::vector<std::uint64_t> PickBehind(std::uint64_t First, const xmath::fvec3& Origin, const xmath::fvec3& Dir, float MaxT) noexcept
        {
            std::vector<std::uint64_t> All{ First };
            if (!m_pRender || First == xecs::component::entity::invalid_entity_v) return All;
            const float L = Dir.Length(); const auto D = Dir * (1.0f / std::max(L, 1e-12f));
            const float MaxLen = MaxT == std::numeric_limits<float>::max() ? MaxT : MaxT * L;
            float tFrom = 0;
            for (int k = 0; k < 8; ++k)
            {
                xmath::fvec3 C, H; xmath::fquat Q;
                if (!m_pRender->EntityBox(m_pGameMgr.get(), All.back(), C, Q, H)) break;
                const auto Qi = Q.ConjugateCopy(); const auto o = Qi * (Origin - C), d = Qi * D;
                float tExit = std::numeric_limits<float>::max();
                for (int a = 0; a < 3; ++a) { const float da = a == 0 ? d.m_X : a == 1 ? d.m_Y : d.m_Z, oa = a == 0 ? o.m_X : a == 1 ? o.m_Y : o.m_Z, ha = a == 0 ? H.m_X : a == 1 ? H.m_Y : H.m_Z; if (std::abs(da) > 1e-9f) tExit = std::min(tExit, ((da > 0 ? ha : -ha) - oa) / da); }
                if (tExit == std::numeric_limits<float>::max() || tExit <= tFrom || tExit >= MaxLen) break;
                tFrom = tExit + 1e-3f;
                const auto Next = PickWithRoles(Origin + D * tFrom, D, MaxLen == std::numeric_limits<float>::max() ? MaxLen : MaxLen - tFrom);
                if (Next == xecs::component::entity::invalid_entity_v || std::ranges::find(All, Next) != All.end()) break;
                All.push_back(Next);
            }
            return All;
        }
        std::uint64_t PickWithRoles(const xmath::fvec3& Origin, const xmath::fvec3& Dir, float MaxT) noexcept
        {
            role_sets Sets;
            BuildRoleSets(*m_pGameMgr, m_State, Sets);
            if (Sets.m_Context.empty()) return m_pRender->Pick(m_pGameMgr.get(), Origin, Dir, MaxT, xlionrender::view::SCENE);
            return m_pRender->PickRoles(m_pGameMgr.get(), Origin, Dir, MaxT, xlionrender::view::SCENE, Sets.Roles(m_FadeColor, 0.65f));
        }

        // The "Editor" window's 3D viewport body: camera + ground grid, shared with every other editor via
        // xeditor_tools. Runs inside RenderToolbarHost's own child window (the toolbar host's own comment
        // documents that its RenderBody callback already gets a dedicated child region), so
        // GetContentRegionAvail/GetCursorScreenPos here are exactly the viewport rect. No shadow caster
        // exists for Level geometry yet, so the grid is always lit (a zero shadow matrix - the same "no
        // shadow" convention xeditor_tools::grid::Draw already documents).
        // K4 (a stick-driven character): the player's input for this Level's game, polled once a frame while Play has this viewport's focus
        // (WASD / arrows, Shift runs, Space jumps, a gamepad's left stick through ImGui), the stick also turned into the world by this camera.
        // Held state only, rebuilt every frame (no stuck keys; zero when the focus is elsewhere, while typing, or while the camera is flown with
        // the right mouse). Fable's review 2026-11-17: per game, not global; clamp the diagonal; a radial deadzone on the pad.
        // The Play tools (Tomas 2026-11-19: shoot boxes at a ragdoll to see how stable she is; grab and pull as the ragdoll editor's hand; a key
        // changes the mode, the viewport says which): 0 the game (clicks select), 1 the box cannon (a left click fires at the mouse), 2 the hand (a
        // left drag pulls the dynamic body under the mouse). T cycles them in Play.
        int     m_PlayTool  = 0;
        bool    m_bHandHeld = false;
        xeditor::pick_cycle m_PickCycle;        // click again without moving: the entity behind the one picked (ux_language S1b)
        bool    m_bCmdHand  = false;        // (the Hand command's hold: the H key's per-frame release leaves it alone)
        float   m_HandDist  = 0;
        static constexpr const char* play_tool_names_v[] = { "B: fire a box at the mouse    hold H: pull the body under the mouse (hand)", "B: fire a box at the mouse    hold H: pull the body under the mouse (hand)", "B: fire a box at the mouse    hold H: pull the body under the mouse (hand)" };
        void HandRelease() noexcept { if (m_bHandHeld && m_pGameMgr) xlioncore::Ecs(*m_pGameMgr).HandRelease(); m_bHandHeld = false; }

        // The box cannon: a 0.3 m, 2 kg box from Origin along Dir at 12 m/s. Made as the game
        // makes an entity (CreateEntityWith: through the build plan, so its collider and body are built - C69), with its first values set
        // before it is made; a runtime entity of no scene (it goes away with Play). The primitive cube of the engine as its mesh.
        std::string ShootBox(const xmath::fvec3& Origin, const xmath::fvec3& Dir) noexcept
        {
            if (!m_pGameMgr) return "FireBox: no world";
            auto& Ecs = xlioncore::Ecs(*m_pGameMgr);
            static constexpr const char* Names[] = { "Transform", "Mesh", "Physics", "PhysicsBodyProperties", "PhysicsColliderBox", "PhysicsDynamics" };
            std::vector<const xecs::component::type::info*> All; Ecs.ListComponentTypes(All);
            std::vector<xecs::component::type::guid> Guids;
            for (const char* N : Names) for (const auto* p : All) if (p && p->m_pName && std::strcmp(p->m_pName, N) == 0) { Guids.push_back(p->m_Guid); break; }
            if (Guids.size() != std::size(Names)) return "FireBox: a component type is missing (Mesh: no render module?): not fired";
            struct shot { xmath::fvec3 P, V; } Shot{ Origin + Dir.NormalizeSafeCopy() * 0.8f, Dir.NormalizeSafeCopy() * 12.0f };
            const auto E = Ecs.CreateEntityWith(Guids, [](void* pUser, const xecs::component::type::info& Info, void* pData) noexcept
            {
                const auto& S = *static_cast<const shot*>(pUser);
                auto Set = [&](const std::string& Path, const std::string& V) { xscene::commands::SetDataPropertyText(pData, Info, Path, V); };
                const std::string_view N = Info.m_pName ? Info.m_pName : "";
                if (N == "Transform")
                {
                    Set("Transform/Position/X", std::to_string(S.P.m_X)); Set("Transform/Position/Y", std::to_string(S.P.m_Y)); Set("Transform/Position/Z", std::to_string(S.P.m_Z));
                    for (const char* a : { "X", "Y", "Z" }) Set(std::string("Transform/Scale/") + a, "0.3");
                }
                else if (N == "PhysicsDynamics")
                {
                    Set("PhysicsDynamics/LinearVelocity/X", std::to_string(S.V.m_X)); Set("PhysicsDynamics/LinearVelocity/Y", std::to_string(S.V.m_Y)); Set("PhysicsDynamics/LinearVelocity/Z", std::to_string(S.V.m_Z));
                    Set("PhysicsDynamics/Mass", "2");
                }
                else if (N == "Mesh") Set("Mesh/Geom", "5E1CE0A110000009, E5359948C52D26D1");
                else if (N == "PhysicsBodyProperties")     // (a projectile: xlioncore::physics::kProjectileCategoryBit (1 << 61) and kProjectileMaskBits (all but the
                {                                         // capsule's 1 << 62) - it hits the ragdoll's hit shapes and the world, not the player's capsule)
                    Set("PhysicsBodyProperties/CategoryBits", "2305843009213693952"); Set("PhysicsBodyProperties/MaskBits", "13835058055282163711");
                }
            }, &Shot);
            std::printf("[Cannon] box fired from %.2f %.2f %.2f at %.1f m/s: entity 0x%llX%c", Shot.P.m_X, Shot.P.m_Y, Shot.P.m_Z, Shot.V.Length(), (unsigned long long)E.m_Value, 10); std::fflush(stdout);
            return std::format("FireBox: a box from {:.2f} {:.2f} {:.2f} at {:.1f} m/s (entity 0x{:X})", Shot.P.m_X, Shot.P.m_Y, Shot.P.m_Z, Shot.V.Length(), E.m_Value);
        }

        // Where the player's character is (world): the entity whose CharacterController has Player on (its capsule), read from the ECS like
        // GetWorldPose - no field in the shared xlioncore::game (a member there changed its layout and broke the Game/module tests, 2026-12-04)
        bool PlayerPosition( xmath::fvec3& Out ) noexcept
        {
            if (!m_pGameMgr) return false;
            auto& Ecs = xlioncore::Ecs(*m_pGameMgr);
            const xecs::component::type::info* pInfo = nullptr;
            const auto Try = [&](xecs::component::entity E) noexcept
            {
                const auto* pC = static_cast<const xlioncore::physics::character_controller*>(Ecs.ResolveComponent(E, xlioncore::physics::character_controller::typedef_v.m_Guid, pInfo));
                if (!pC || !pC->m_bPlayer) return false;
                const auto* pT = static_cast<const xlioncore::transform*>(Ecs.ResolveComponent(E, xlioncore::transform::typedef_v.m_Guid, pInfo));
                if (!pT) return false;
                Out = xlioncore::WorldOf(*pT, Ecs.ParentOf(E)).m_Position;
                return true;
            };
            if (m_PlayerEntity.m_Value && Try(m_PlayerEntity)) return true;
            m_PlayerEntity = {};
            if (m_PlayerSearchWait > 0) { --m_PlayerSearchWait; return false; }
            for (auto& G : m_State.m_OpenScenes)
                if (auto* pS = m_pGameMgr->m_SceneMgr.Find(G))
                    for (const auto& [Local, Runtime] : pS->m_LocalToRuntime)
                        if (const xecs::component::entity E{ Runtime.m_Value }; Try(E)) { m_PlayerEntity = E; return true; }
            m_PlayerSearchWait = 30;     // (ponytail: a scan every 30 frames while there is no player; a cached entity is checked each frame)
            return false;
        }

        void PollPlayerInput() noexcept
        {
            auto& In = m_Game.m_Input; In = {};
            if (m_State.m_PlayState != xlevel::level_state::play_state::Playing) return;
            if (!ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) || ImGui::GetIO().WantTextInput || ImGui::IsMouseDown(ImGuiMouseButton_Right)) return;
            auto K = [](ImGuiKey a, ImGuiKey b) { return (ImGui::IsKeyDown(a) || ImGui::IsKeyDown(b)) ? 1.0f : 0.0f; };
            float x = K(ImGuiKey_D, ImGuiKey_RightArrow) - K(ImGuiKey_A, ImGuiKey_LeftArrow), y = K(ImGuiKey_W, ImGuiKey_UpArrow) - K(ImGuiKey_S, ImGuiKey_DownArrow);
            auto A = [](ImGuiKey k) { const auto* p = ImGui::GetKeyData(k); return p ? p->AnalogValue : 0.0f; };
            const float gx = A(ImGuiKey_GamepadLStickRight) - A(ImGuiKey_GamepadLStickLeft), gy = A(ImGuiKey_GamepadLStickUp) - A(ImGuiKey_GamepadLStickDown);
            bool bPad = false;
            if (const float m = std::hypot(gx, gy); m > 0.24f && m > std::hypot(x, y)) { const float s = std::min(1.0f, (m - 0.24f) / 0.76f) / m; x = gx * s; y = gy * s; bPad = true; }
            if (const float m = std::hypot(x, y); m > 1.0f) { x /= m; y /= m; }
            In.m_bActive = true; In.m_Stick[0] = x; In.m_Stick[1] = y;
            In.m_Look[0] = A(ImGuiKey_GamepadRStickRight) - A(ImGuiKey_GamepadRStickLeft); In.m_Look[1] = A(ImGuiKey_GamepadRStickUp) - A(ImGuiKey_GamepadRStickDown);
            if (ImGui::IsKeyDown(ImGuiKey_LeftShift) || ImGui::IsKeyDown(ImGuiKey_RightShift) || (bPad && std::hypot(x, y) > 0.85f)) In.m_Buttons |= xlioncore::game::input::RUN;
            if (ImGui::IsKeyDown(ImGuiKey_Space) || ImGui::IsKeyDown(ImGuiKey_GamepadFaceDown)) In.m_Buttons |= xlioncore::game::input::JUMP;
            if (ImGui::IsKeyDown(ImGuiKey_E) || ImGui::IsKeyDown(ImGuiKey_GamepadFaceLeft)) In.m_Buttons |= xlioncore::game::input::ACTION;
            if (ImGui::IsKeyDown(ImGuiKey_C) || ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_GamepadFaceRight)) In.m_Buttons |= xlioncore::game::input::CROUCH;     // (crouch: C, Ctrl, pad B)
            if (ImGui::IsKeyPressed(ImGuiKey_T, false)) { m_PlayTool = (m_PlayTool + 1) % 3; HandRelease(); }      // the Play tools (Tomas 2026-11-19): T cycles them
            auto F = m_GameCamera.m_View.getForward(); F.m_Y = 0;             // (camera-relative to the GAME window's camera: forward on the ground, right = forward x up)
            if (F.LengthSq() < 1e-8f) F = xmath::fvec3(0, 0, 1);
            F = F.NormalizeSafeCopy(); const auto R = F.Cross(xmath::fvec3(0, 1, 0));
            const auto W = R * x + F * y;
            In.m_MoveWorld[0] = W.m_X; In.m_MoveWorld[1] = W.m_Z;
        }

        // The Game window (Tomas 2026-12-04 08:08Z: 'a Game View must be its own separate window'): while Playing, a dockable window that draws the
        // game from its own follow camera - the GAME view, rendered by its own renderer (no grid, gizmos or picking) - and takes the player's input
        // only while it has focus (W A S D, the mouse turns its camera with no button held, the wheel its distance). The editor's viewport keeps
        // the editor camera and the editor's keys.
        void SetGameCapture(bool bOn) noexcept
        {
            if (bOn == m_bGameCaptured) return;
            m_bGameCaptured = bOn; m_bGameWarped = false;
            if (auto* pCtx = ActionContext()) pCtx->m_bSuspended = bOn;     // (the editor's hot-keys are held off while the game has the input - Tomas 10:35Z)
            ::ShowCursor(bOn ? FALSE : TRUE);
            std::printf("[GameView] mouse %s%c", bOn ? "captured (hidden, held at the centre; Esc releases)" : "released", 10); std::fflush(stdout);
        }
        void RenderGameWindow() noexcept
        {
            const bool bPlaying = m_State.m_PlayState == xlevel::level_state::play_state::Playing;
            if (bPlaying != m_bWasPlaying) { (bPlaying ? m_bFocusGame : m_bFocusEditor) = true; m_bWasPlaying = bPlaying; }     // (Tomas 12:51Z: Play brings the Game window to the front, selected; Stop the Editor view)     // (Tomas 09:53Z: the Game window stays when the game stops - it shows the scene from its camera and says to press Play)
            if (!bPlaying) { m_bGameFollowing = false; if (m_bGameCaptured) SetGameCapture(false); }
            std::snprintf(m_GameWindowName, sizeof(m_GameWindowName), !bPlaying ? "Game - stopped (press Play)###%s.Game" : m_bGameCaptured ? "Game - playing (Esc releases the mouse)###%s.Game" : "Game - click to play (Esc releases the mouse)###%s.Game", m_Names.m_RootId);     // (Tomas 09:46Z: Esc leaves the game view - say so in the title)
            ImGui::SetNextWindowSize(ImVec2(960.0f, 540.0f), ImGuiCond_FirstUseEver);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            { static const char* s_pRect = std::getenv("XLION_GAMEVIEW_RECT");     // (tests only, item 150: x,y,w,h - the Game window put there, undocked, every frame; a picture of it by CaptureWindow)
              float r[4]; if (s_pRect && std::sscanf(s_pRect, "%f,%f,%f,%f", &r[0], &r[1], &r[2], &r[3]) == 4) { const ImVec2 O = ImGui::GetMainViewport()->Pos; ImGui::SetNextWindowPos(ImVec2(O.x + r[0], O.y + r[1]), ImGuiCond_Always); ImGui::SetNextWindowSize(ImVec2(r[2], r[3]), ImGuiCond_Always); ImGui::SetNextWindowDockID(0, ImGuiCond_Always); } }
            xlevel::editor_tabs::SetNextLevelEditorToolClass();     // (scoped to this Level editor's dock space, as its other panels - Tomas 09:18Z: 'so the docking works as expected')
            if (m_bFocusGame) { ImGui::SetNextWindowFocus(); m_bFocusGame = false; }
            if (ImGui::Begin(m_GameWindowName))
            {
                if (bPlaying && m_bGameCaptured) PollPlayerInput(); else m_Game.m_Input = {};     // (Tomas 10:49Z: in editor mode the game hears no key or mouse; in game mode the editor hears none - the game only reads input while it holds it)
                if (!m_bGameCamSet) { m_GameCamera = m_Camera; m_bGameCamSet = true; }
                const ImVec2 Avail = ImGui::GetContentRegionAvail(), Min = ImGui::GetCursorScreenPos();
                if (Avail.x > 1.0f && Avail.y > 1.0f)
                {
                    if (xmath::fvec3 Pp; PlayerPosition(Pp))
                    {
                        const xmath::fvec3 P(Pp.m_X, Pp.m_Y + 1.4f, Pp.m_Z);
                        if (!m_bGameFollowing) { m_bGameFollowing = true; m_GameCamera.m_State.m_Mode = xeditor_tools::camera_mode::ORBIT; m_GameCamera.m_Target = P; m_GameCamera.m_Distance = 4.5f; m_GameCamera.m_Angles.m_Pitch.m_Value = -0.3f;
                                                 m_GameCamera.m_View.setFov(60_xdeg); m_GameCamera.m_View.setNearZ(0.01f); m_GameCamera.m_View.setFarZ(10000.0f); }
                        const float Dt = std::max(ImGui::GetIO().DeltaTime, 0.0f);
                        m_GameCamera.m_Target = m_GameCamera.m_Target + (P - m_GameCamera.m_Target) * (1.0f - std::exp(-Dt / 0.12f));
                    }
                    // (Tomas 09:46Z: the game view hides the mouse and keeps it at its centre, however far it moves; Esc leaves it. Captured by a click in it)
                    if (m_bGameCaptured && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) SetGameCapture(false);     // (Esc only: the focus test released it at once in the docked window - Tomas 09:52Z 'mouse does not work')
                    ImVec2 D(0, 0);
                    if (m_bGameCaptured)
                    {
                        // (the xGPU ImGui backend runs multi-viewport: ImGui positions are screen positions; it ignores ImGui's cursor shape, so the
                        //  cursor is hidden through Win32 - ShowCursor counts, paired in SetGameCapture)
                        const POINT C{ LONG(Min.x + Avail.x * 0.5f), LONG(Min.y + Avail.y * 0.5f) }; POINT P{};
                        if (::GetCursorPos(&P)) { if (m_bGameWarped) D = ImVec2(float(P.x - C.x), float(P.y - C.y)); ::SetCursorPos(C.x, C.y); m_bGameWarped = true; }
                    }
                    else m_bGameWarped = false;
                    if (m_bGameCaptured)
                    {
                        m_GameCamera.m_Angles.m_Yaw.m_Value   -= D.x * 0.005f;
                        m_GameCamera.m_Angles.m_Pitch.m_Value  = std::clamp(m_GameCamera.m_Angles.m_Pitch.m_Value - D.y * 0.005f, -1.3f, 0.6f);
                        if (const float W = ImGui::GetIO().MouseWheel; W != 0) m_GameCamera.m_Distance = std::clamp(m_GameCamera.m_Distance * std::exp(-0.15f * W), 1.5f, 20.0f);
                    }
                    m_GameCamera.UpdateView(Min, Avail.x, Avail.y);
                    ImGui::InvisibleButton("##game", Avail);     // (the window's area takes the clicks: focus and hover, nothing is picked)
                    if (bPlaying && !m_bGameCaptured && ImGui::IsItemClicked()) SetGameCapture(true);
                    if (!bPlaying) { const char* pMsg = "Stopped - press Play"; const ImVec2 Ts = ImGui::CalcTextSize(pMsg); ImGui::GetWindowDrawList()->AddText(ImVec2(Min.x + (Avail.x - Ts.x) * 0.5f, Min.y + 12.0f), IM_COL32(255, 255, 255, 220), pMsg); }
                    if (m_pRender)
                        if (auto* pHost = xeditor::host::current(); auto* pWindow = pHost ? pHost->find<xgpu::window>() : nullptr)
                        {
                            m_pRender->RenderScene(m_pGameMgr.get(), *pWindow, m_GameCamera.m_View, static_cast<int>(Avail.x), static_cast<int>(Avail.y), xlionrender::view::GAME
                                                  , [](xgpu::cmd_buffer&, void*) noexcept {}, this, nullptr);
                            xgpu::tools::imgui::AddCustomRenderCallback([this](xgpu::cmd_buffer& CmdBuffer, const ImVec2&, const ImVec2&) { m_pRender->BlitGameScene(m_pGameMgr.get(), CmdBuffer); });
                            if (!m_bGameViewSaid) { m_bGameViewSaid = true; std::printf("[GameView] drawing %dx%d, camera on the player: %s%c", int(Avail.x), int(Avail.y), m_bGameFollowing ? "yes" : "no", 10); std::fflush(stdout); }
                        }
                }
            }
            ImGui::End();
            ImGui::PopStyleVar();
        }

        void RenderViewport() noexcept
        {
            // (player input is polled by the Game window now, only while it has focus: the editor's viewport keeps the editor's keys and camera)
            if (!m_pDevice) { ImGui::TextDisabled("Editor"); return; }
            const bool bFirstInit = !m_Grid.m_bReady;
            if (!m_Grid.Init(*m_pDevice, false)) { ImGui::TextDisabled("Editor"); return; }
            if (bFirstInit)
            {
                // A zero near/far (xgpu::tools::view's own default) clips the 100-unit grid entirely -
                // every other editor's own camera setup already sets this before first use.
                m_Camera.m_View.setFov(60_xdeg);
                m_Camera.m_View.setNearZ(0.01f);
                m_Camera.m_View.setFarZ(10000.0f);

                // Every other editor's camera auto-fits around real geometry (m_bReframe fits m_Radius/
                // m_Center); Level starts with no geometry to fit to, so a zero-pitch default look would
                // stare straight along the horizon - the flat ground plane edge-on, invisible. Start at a
                // fixed 3/4-overhead framing instead, the same kind of default every other editor's own
                // camera ends up at once it has fit around something.
                m_Camera.m_bReframe = false;
                m_Camera.m_Distance = 15.0f;
                m_Camera.m_Angles   = xmath::radian3(-30_xdeg, 45_xdeg, 0_xdeg);
                m_Camera.m_Target   = { 0, 0, 0 };

                if (m_pRender) m_pRender->Init(*m_pDevice);
            }
            if (m_bAimPending) { m_bAimPending = false; m_Camera.m_Target = m_AimTarget; m_CameraAimedAt = m_State.m_SelectedEntityId; }

            const ImVec2 Avail = ImGui::GetContentRegionAvail();
            const ImVec2 Min   = ImGui::GetCursorScreenPos();
            if (Avail.x <= 1.0f || Avail.y <= 1.0f) return;

            // View matrices must be current before the gizmo below, which in turn must run before the
            // InvisibleButton (see the gizmo block's comment) - so this is one frame stale relative to
            // this frame's HandleInput() orbit adjustment. Only visible while actively orbiting, and
            // orbiting (right/middle) and dragging the gizmo (left) are mutually exclusive anyway.
            // A new selection (from the viewport, the tree, undo...) becomes the point the camera orbits around and looks at.
            // Only when the selection changes, so orbiting and panning afterwards stay free.
            if (m_State.m_SelectedEntityId != m_CameraAimedAt)
            {
                m_CameraAimedAt = m_State.m_SelectedEntityId;
                if (m_CameraAimedAt != xecs::scene::invalid_permanent_id_v)
                    if (auto* pXform = xscene::commands::ResolveTransform(m_CmdContext, m_State.m_SelectedEntityScene, m_State.m_SelectedEntityId))
                    {
                        // The orbit that puts the entity at the target from where the eye is now: eye = target + RotateY(yaw)(RotateX(pitch)((0,0,distance))).
                        const auto  Eye = m_Camera.m_View.getPosition();
                        const auto  Off = Eye - xlioncore::WorldOf(*pXform, xlioncore::Ecs(m_CmdContext.World()).ParentOf(xscene::commands::ResolvePropertyTarget(m_CmdContext, m_State.m_SelectedEntityScene, m_State.m_SelectedEntityId, xlioncore::transform::typedef_v.m_Guid.m_Value).m_Entity)).m_Position;
                        const float Len = std::sqrt(Off.m_X * Off.m_X + Off.m_Y * Off.m_Y + Off.m_Z * Off.m_Z);
                        if (Len > 0.05f)           // the eye is on top of it: no direction to turn to
                        {
                            constexpr float Pi = 3.14159265f;
                            auto& G     = m_CameraGlide;
                            G.m_Eye     = Eye;
                            G.m_Pitch   = m_Camera.m_Angles.m_Pitch.m_Value;
                            G.m_Yaw     = m_Camera.m_Angles.m_Yaw.m_Value;
                            G.m_Distance= m_Camera.m_Distance;
                            const float Limit = 89.0f * Pi / 180.0f;
                            G.m_dPitch  = std::clamp(-std::asin(std::clamp(Off.m_Y / Len, -1.0f, 1.0f)), -Limit, Limit) - G.m_Pitch;
                            float dYaw  = std::atan2(Off.m_X, Off.m_Z) - G.m_Yaw;
                            G.m_dYaw    = dYaw - 2.0f * Pi * std::round(dYaw / (2.0f * Pi));      // the short way round
                            G.m_dDistance = Len - G.m_Distance;
                            G.m_T       = 0.0f;
                        }
                    }
            }

            // Glide, easing in and out. Grabbing the camera (orbit / pan / fly) ends the glide.
            if (m_CameraGlide.m_T < 1.0f)
            {
                constexpr float Seconds = 0.3f;
                auto& G = m_CameraGlide;
                if (ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle)) G.m_T = 1.0f;
                else
                {
                    G.m_T = std::min(1.0f, G.m_T + ImGui::GetIO().DeltaTime / Seconds);
                    const float u = G.m_T;
                    const float t = u * u * u * (u * (u * 6.0f - 15.0f) + 10.0f);                    // smootherstep: slow start, fast middle, slow stop

                    m_Camera.m_Angles.m_Pitch.m_Value = G.m_Pitch + G.m_dPitch * t;
                    m_Camera.m_Angles.m_Yaw.m_Value   = G.m_Yaw   + G.m_dYaw   * t;
                    m_Camera.m_Distance               = G.m_Distance + G.m_dDistance * t;

                    // Keep the eye where it was: the target is the eye minus the orbit offset of these angles.
                    xmath::fvec3 Orbit(0, 0, m_Camera.m_Distance);
                    Orbit.RotateX(m_Camera.m_Angles.m_Pitch);
                    Orbit.RotateY(m_Camera.m_Angles.m_Yaw);
                    m_Camera.m_Target = G.m_Eye - Orbit;
                }
            }

            // The follow camera (Tomas 2026-12-03 17:10Z, the player-controller gym: W A S D moves the player, the mouse moves the camera): while Playing
            // with a stick-driven character, the camera orbits it - the mouse turns it with no button held (as a game), the wheel sets the distance,
            // the target glides after the character. V toggles it (C is crouch) (off: the editor's own camera, as before).
            if (ImGui::IsKeyPressed(ImGuiKey_V, false) && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows) && !ImGui::GetIO().WantTextInput) m_bFollowCam = !m_bFollowCam;
            if (xmath::fvec3 Pp; m_bFollowCam && m_State.m_PlayState == xlevel::level_state::play_state::Playing && PlayerPosition(Pp))
            {
                const xmath::fvec3 P(Pp.m_X, Pp.m_Y + 1.4f, Pp.m_Z);
                if (!m_bFollowing) { m_bFollowing = true; m_Camera.m_State.m_Mode = xeditor_tools::camera_mode::ORBIT; m_Camera.m_Target = P; m_Camera.m_Distance = 4.5f; m_Camera.m_Angles.m_Pitch.m_Value = -0.3f; }
                const float Dt = std::max(ImGui::GetIO().DeltaTime, 0.0f);
                m_Camera.m_Target = m_Camera.m_Target + (P - m_Camera.m_Target) * (1.0f - std::exp(-Dt / 0.12f));
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows) && ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows))
                {
                    const ImVec2 D = ImGui::GetIO().MouseDelta;
                    m_Camera.m_Angles.m_Yaw.m_Value   -= D.x * 0.005f;
                    m_Camera.m_Angles.m_Pitch.m_Value  = std::clamp(m_Camera.m_Angles.m_Pitch.m_Value - D.y * 0.005f, -1.3f, 0.6f);
                    if (const float W = ImGui::GetIO().MouseWheel; W != 0) m_Camera.m_Distance = std::clamp(m_Camera.m_Distance * std::exp(-0.15f * W), 1.5f, 20.0f);
                }
            }
            else m_bFollowing = false;
            { static const bool s_FromGame = std::getenv("XLION_EDITORCAM_FROM_GAME") != nullptr; if (s_FromGame && m_bGameFollowing) { m_Camera.m_State.m_Mode = m_GameCamera.m_State.m_Mode; m_Camera.m_Target = m_GameCamera.m_Target; m_Camera.m_Distance = m_GameCamera.m_Distance; m_Camera.m_Angles = m_GameCamera.m_Angles; } }     // (tests only, item 150: the editor view from the Game camera, to compare the two renderers)
            m_Camera.UpdateView(Min, Avail.x, Avail.y);

            // The 3D scene is queued FIRST, before the gizmo: AddCustomRenderCallback just inserts a
            // callback into this window's draw list, and draw-list order IS paint order. The gizmo's
            // own vertices (below) must come after these or the opaque scene paints over it (direct user
            // report: "you are rendering the gizmo using the ZBuffer"). Queueing early changes nothing
            // about WHAT these draw - the lambdas run at render time and read live state (Transform,
            // camera, SetSelectedEntity - which is still set further down, after click-to-pick).
            //
            // Grid: color-only editor helper - never submitted to xlionrender's entity draw/pick list.
            // Always drawn; grid does not participate in selection (CPU pick + ground MaxT only).
            //
            // The world's Meshes, lights and Environment go through the forward renderer (xlionrender::instance: shadows, probes,
            // GI) into the world's own view, recorded now (render passes: before the UI is rendered), blitted by the first callback.
            // The grid is that render's overlay: drawn with the scene's depth, so meshes hide it. Without the render module: the grid alone.
            bool bScene = false;
            if (m_pRender)
                if (auto* pHost = xeditor::host::current(); auto* pWindow = pHost ? pHost->find<xgpu::window>() : nullptr)
                {
                    role_sets Sets;
                    BuildRoleSets(*m_pGameMgr, m_State, Sets);
                    const auto Roles = Sets.Roles(m_FadeColor, 0.65f);
                    auto Options = m_ViewOptions;                                           // the foreground: first on the host's shared GI allowance
                    Options.m_GITraceAllowanceMs = pHost->m_GIAllowance.Grant(true);
                    Options.m_bBoxesOnly         = m_MeshBudget.m_bBoxesOnly;      // huge meshes: their boxes, or the clusters the frame budget allows
                    Options.m_FrameBudgetMs      = m_MeshBudget.FrameBudgetMs();
                    Options.m_bNoGPUCull         = !m_MeshBudget.m_bGPUCull;        // GPU cluster culling: the toolbar's Cull, Occl, Freeze
                    Options.m_bNoGPUOcclusion    = !m_MeshBudget.m_bOcclusion;
                    Options.m_bFreezeCull        = m_MeshBudget.m_bFreeze;
                    m_pRender->SetViewOptions(m_pGameMgr.get(), Options);
                    m_GridViewW = Avail.x; m_GridViewH = Avail.y;
                    m_pRender->RenderScene(m_pGameMgr.get(), *pWindow, m_Camera.m_View, static_cast<int>(Avail.x), static_cast<int>(Avail.y), xlionrender::view::SCENE
                                          , [](xgpu::cmd_buffer& CmdBuffer, void* pUser) noexcept
                                            {
                                                auto& S = *static_cast<session*>(pUser);
                                                if (!S.m_bShowGrid) return;
                                                const auto J = S.m_pRender->OverlayJitter(S.m_pGameMgr.get());     // (the scene depth's TAA jitter, in pixels: the grid matches it)
                                                S.m_Grid.Draw(CmdBuffer, S.m_Camera.m_View.getW2C(), S.m_Camera.m_View.getPosition(), xmath::fmat4::fromZero(), 0.0f
                                                             , { J.m_X * 0.5f * S.m_GridViewW, J.m_Y * 0.5f * S.m_GridViewH }
                                                             , S.m_pRender->OverlaySource(S.m_pGameMgr.get())       // (what the lines draw over, the fill included)
                                                             , S.m_pRender->OverlayPhase(S.m_pGameMgr.get()) == 0 ? 1 : 2);     // (the fill in the first overlay pass, the lines in the second)
                                            }
                                          , this, Sets.m_Context.empty() ? nullptr : &Roles);
                    pHost->m_GIAllowance.Used(m_pRender->GITraceMs(m_pGameMgr.get()), true);
                    UpgradeOldMaterials();
                    bScene = true;
                }
            {   // what it did not draw the inside of (Boxes, Budget): their boxes, drawn below
                constexpr int kMaxBoxes = 8192;
                m_NotDrawnBoxes.resize(kMaxBoxes);
                const int n = bScene ? m_pRender->NotDrawnBoxes(m_pGameMgr.get(), m_NotDrawnBoxes.data(), kMaxBoxes) : 0;
                m_NotDrawnBoxes.resize(static_cast<std::size_t>(std::clamp(n, 0, kMaxBoxes)));
            }
            if (bScene && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
            {   // the GPU culling's numbers for the toolbar's hints (DescribeScene's GPUCull lines), while the mouse is over the viewport
                char Text[4096];
                const int n = m_pRender->DescribeScene(m_pGameMgr.get(), Text, int(sizeof(Text)));
                m_CullStats.clear();
                for (std::string_view All(Text, static_cast<std::size_t>(std::clamp(n, 0, int(sizeof(Text)) - 1))); !All.empty(); )
                {
                    const auto e = All.find('\n');
                    const auto Line = All.substr(0, e);
                    if (Line.starts_with("GPUCull")) { m_CullStats += Line.substr(7); m_CullStats += '\n'; }
                    All = e == std::string_view::npos ? std::string_view{} : All.substr(e + 1);
                }
            }
            xgpu::tools::imgui::AddCustomRenderCallback([this, bScene](xgpu::cmd_buffer& CmdBuffer, const ImVec2&, const ImVec2&)
            {
                if (bScene) m_pRender->BlitScene(m_pGameMgr.get(), CmdBuffer);
                else if (m_bShowGrid) m_Grid.Draw(CmdBuffer, m_Camera.m_View.getW2C(), m_Camera.m_View.getPosition(), xmath::fmat4::fromZero());
            });

            // Structural changes (new entities, AddComponent archetype migrations) stay in a pending
            // list until flushed - normally only done once per frame inside GameMgr.Run(), which only
            // runs while Playing. The editor needs entities visible to Search/Foreach (render, gizmos,
            // ...) as soon as they're created, not just after the first Play - flush unconditionally,
            // every frame, here. Cheap no-op when the pending list is empty (the common case).
            xlioncore::Ecs(*m_pGameMgr).UpdateStructuralChanges();

            // The host's own turn, every frame (Stopped/Paused/Playing alike): Draw has LIONRender's own
            // system collect its entities (after GameMgr.Run() finished, when Playing) and issues the GPU commands.
            {
                const auto Bg = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);          // what the context fades to: the background of the viewport
                m_FadeColor[0] = Bg.x; m_FadeColor[1] = Bg.y; m_FadeColor[2] = Bg.z;
            }
            xgpu::tools::imgui::AddCustomRenderCallback([this, Avail, Fade = std::array<float, 3>{ m_FadeColor[0], m_FadeColor[1], m_FadeColor[2] }](xgpu::cmd_buffer& CmdBuffer, const ImVec2&, const ImVec2&)
            {
                // Read at render time, so the click-to-pick further down this frame is already in. Every open Level draws its
                // own world, with its own selection outlined.
                if (!m_pRender) return;
                m_pRender->SetSelectedEntity(m_State.m_SelectedEntity.m_Value);
                DrawWithRoles(CmdBuffer, m_Camera.m_View.getW2C(), Avail.x, Avail.y, Fade);     // the editor's viewport: the scene view
            });

            // The boxes of what the render did not draw the inside of (the toolbar's Boxes and Budget), over the scene and under the gizmo: the selection's in its color
            xeditor::mesh_budget::DrawBoxes(*ImGui::GetWindowDrawList(), m_Camera.m_View.getW2C(), Min, Avail, m_NotDrawnBoxes, m_State.m_SelectedEntity.m_Value);

            // Gizmo (Move/Rotate/Scale tools, m_SceneTool 1/2/3) - drives the primary selection's
            // Transform through the command system (Translate/Rotate/Scale, xscene_commands_transform_gizmo.h).
            // Execute() fires once, on mouse-release, not per-frame - m_bGizmoWasUsing/m_GizmoBefore*
            // capture the value at drag-start so the undo entry's Before/After spans the whole drag.
            //
            // Three ImGuizmo requirements, all confirmed from its source (direct user report: "I can
            // not click on them"):
            //  - Draws into THIS window's draw list (SetDrawlist() with no argument): hover detection
            //    (IsHoveringWindow, via ComputeContext's mbMouseOver) requires g.HoveredWindow to be the
            //    draw list's OWNER window. The foreground draw list has no owner window, so hover never
            //    registered there.
            //  - ImGuizmo::BeginFrame() once per frame before Manipulate(): it resets mbOverGizmoHotspot,
            //    which HandleTranslation/Rotation/Scale OR-accumulate and then use to force MT_NONE
            //    ("another gizmo already claimed the hotspot this frame"). Never resetting it meant the
            //    first hovered frame latched it true forever, and no handle could ever be grabbed.
            //    BeginFrame's own full-viewport "gizmo" window is NoInputs (never becomes HoveredWindow)
            //    and draws nothing here, since SetDrawlist() below redirects to this window's list.
            //  - Hover is read with IsOver(Operation), which computes live from the mouse.
            //  - Runs BEFORE the viewport InvisibleButton, which is skipped entirely while the gizmo is
            //    hovered/in use (see below): CanActivate() requires !IsAnyItemHovered(), and that checks
            //    g.HoveredIdPreviousFrame too - so the button must not claim hover on the frames BEFORE
            //    the click either, not just the click frame.
            bool bGizmoInteracting = false;
            const bool bHasSelection = m_State.m_SelectedEntityId != xecs::scene::invalid_permanent_id_v;
            // One selection at a time: an entity selected (a click, the tree) deselects the human figure
            if (bHasSelection && m_State.m_SelectedEntityId != m_ScaleRefsLastEntity) m_ScaleRefs.m_iSelected = -1;
            m_ScaleRefsLastEntity = m_State.m_SelectedEntityId;
            const bool bFigureSelected = m_ScaleRefs.m_iSelected >= 0;
            if (bHasSelection || bFigureSelected)
            {
                ImGuizmo::BeginFrame();
                ImGuizmo::SetOrthographic(false);
                ImGuizmo::SetDrawlist();
                ImGuizmo::SetRect(Min.x, Min.y, Avail.x, Avail.y);
            }

            // getV2CScales() deliberately flips Y for this engine's Vulkan NDC convention (see
            // its own comment, xgpu_view_inline.h) - correct for xgpu's actual GPU pipeline, but
            // ImGuizmo is a generic (OpenGL-convention) math library with no idea about that
            // flip, so feeding it getV2C() directly inverted its whole widget's Y axis (direct
            // user report: green arrow pointing down, gizmo visibly wrong). Undo just that one
            // flip for ImGuizmo's own copy by negating clip-space row 1 (every column's row-1
            // term, not just the diagonal - the off-axis frustum term at (1,2) needs it too).
            xmath::fmat4 GizmoProjection = m_Camera.m_View.getV2C();
            GizmoProjection.m_10 = -GizmoProjection.m_10;
            GizmoProjection.m_11 = -GizmoProjection.m_11;
            GizmoProjection.m_12 = -GizmoProjection.m_12;
            GizmoProjection.m_13 = -GizmoProjection.m_13;

            const viewport_tools::view ToolView
            { .m_W2V         = m_Camera.m_View.getW2V()
            , .m_Projection  = GizmoProjection
            , .m_W2C         = m_Camera.m_View.getW2C()
            , .m_Min         = Min
            , .m_Size        = Avail
            , .m_bLocalSpace = m_bLocalSpace
            , .m_bSnap       = ImGui::GetIO().KeyCtrl
            , .m_Eye         = m_Camera.m_View.getPosition()
            , .m_RayDir      = [this](float X, float Y) { return m_Camera.m_View.RayFromScreen(X, Y); }
            };

            // Component viewport tools (collider wireframes for the selection, and the active "Edit
            // Collider"-style edit) - drawn before the Transform gizmo so its handles stay on top.
            bGizmoInteracting |= m_ToolEditor.Run(m_CmdContext, m_State.isPlaying() || !m_bLevelWritable, ToolView);

            // The human figures (editor only), and the Move gizmo of the selected one in place of the entity's
            m_ScaleRefs.Draw(ToolView, *ImGui::GetWindowDrawList());
            if (!m_ToolEditor.isActive() && bFigureSelected) bGizmoInteracting |= m_ScaleRefs.Gizmo(ToolView);

            if (!m_ToolEditor.isActive() && !bFigureSelected && m_SceneTool >= 1 && m_SceneTool <= 3 && bHasSelection && m_bLevelWritable)
            {
                if (auto* pXform = xscene::commands::ResolveTransform(m_CmdContext, m_State.m_SelectedEntityScene, m_State.m_SelectedEntityId))
                {
                    const auto Operation = m_SceneTool == 1 ? ImGuizmo::TRANSLATE : m_SceneTool == 2 ? ImGuizmo::ROTATE : ImGuizmo::SCALE;
                    const auto Mode      = m_bLocalSpace ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

                    // A child's Transform is relative to its parent: the gizmo sits at its world pose and what it does is written back as a relative value (xlioncore_hierarchy.h).
                    auto& GizmoEcs = xlioncore::Ecs(m_CmdContext.World());
                    const auto GizmoTarget = xscene::commands::ResolvePropertyTarget(m_CmdContext, m_State.m_SelectedEntityScene, m_State.m_SelectedEntityId, xlioncore::transform::typedef_v.m_Guid.m_Value);
                    const auto* pGizmoParent = GizmoEcs.ParentOf(GizmoTarget.m_Entity);
                    xlioncore::world_pose GizmoParentWorld;
                    if (pGizmoParent)
                    {
                        const xecs::component::type::info* pInfo = nullptr;
                        if (auto* pParentXform = static_cast<const xlioncore::transform*>(GizmoEcs.ResolveComponent(pGizmoParent->m_Value, xlioncore::transform::typedef_v.m_Guid, pInfo)))
                            GizmoParentWorld = xlioncore::WorldOf(*pParentXform, GizmoEcs.ParentOf(pGizmoParent->m_Value));
                    }

                    xmath::fmat4 World = xlioncore::WorldOf(*pXform, pGizmoParent).Matrix();

                    // Snapshot the pre-drag value every frame we are NOT already mid-drag. The grab itself
                    // only happens inside Manipulate() below, and m_bGizmoWasUsing is already true by the
                    // next frame - so an "IsUsing() && !m_bGizmoWasUsing" check up here could never fire
                    // (direct user report: "the Undo is not working well"). Manipulate() doesn't modify
                    // the matrix on the activation frame itself, so this is still the true pre-drag value.
                    if (!m_bGizmoWasUsing)
                    {
                        m_GizmoBeforePosition = pXform->m_Position;
                        m_GizmoBeforeRotation = pXform->m_Rotation;
                        m_GizmoBeforeScale    = pXform->m_Scale;
                    }

                    if (ImGuizmo::Manipulate(reinterpret_cast<const float*>(&m_Camera.m_View.getW2V()), reinterpret_cast<const float*>(&GizmoProjection)
                        , Operation, Mode, reinterpret_cast<float*>(&World)))
                    {
                        // ImGuizmo writes the result back in the same memory layout it was given, so
                        // xmath's own Extract* (the exact inverse of the setupSRT above) reads it
                        // directly - no round-trip through ImGuizmo's DecomposeMatrixToComponents Euler
                        // angles, whose axis order doesn't match xmath::radian3's ZXY (direct user
                        // report: "the rotation is very strange"). Only the channel this tool edits is
                        // written, so the other two stay bit-exact instead of picking up float drift.
                        if (pGizmoParent)
                        {
                            xlioncore::world_pose New = xlioncore::PoseOf(*pGizmoParent);
                            New.m_Position = World.ExtractPosition(); New.m_Rotation = World.ExtractRotation(); New.m_Scale = World.ExtractScale();
                            xlioncore::LocalFromWorld(GizmoParentWorld, New, pGizmoParent->m_Follow, m_SceneTool == 1, m_SceneTool == 2, m_SceneTool == 3, *pXform);
                            if (m_SceneTool == 2) pXform->m_EditorRotation = pXform->m_Rotation.ToEuler();
                        }
                        else
                        switch (m_SceneTool)
                        {
                        case 1: pXform->m_Position = World.ExtractPosition(); break;
                        case 2: pXform->m_Rotation       = World.ExtractRotation();
                                pXform->m_EditorRotation = pXform->m_Rotation.ToEuler();
                                break;
                        case 3: pXform->m_Scale = World.ExtractScale(); break;
                        }
                        pXform->MarkDirtyToPhysics();
                    }

                    bGizmoInteracting = ImGuizmo::IsOver(Operation) || ImGuizmo::IsUsing();

                    // Mouse just released - commit exactly one undo entry for the whole drag.
                    if (m_bGizmoWasUsing && !ImGuizmo::IsUsing()) CommitGizmoDrag();
                    m_bGizmoWasUsing = ImGuizmo::IsUsing();
                }
            }

            // The viewport InvisibleButton (click-to-pick, and the item the camera input and hotkeys key off) - not
            // submitted on any frame the gizmo is hovered or being dragged. ImGuizmo's CanActivate() needs
            // !IsAnyItemHovered(), which also checks g.HoveredIdPreviousFrame (latched at frame start from the PRIOR
            // frame) - so this button, which spans the whole viewport, must not claim hover on the frames leading up
            // to the click either. Skipping it also keeps the picker's "missed everything -> ClearSelection" branch
            // from firing on a click meant for the gizmo.
            // The gizmo only takes the left mouse button, though: while it is merely hovered the viewport still owns
            // the keyboard (F, Esc, right-mouse fly W A S D Q E) and the right/middle mouse and wheel. A Dummy of the
            // same rect stands in for the button then - an item with no ID never claims hover, so ImGuizmo can still
            // activate - and the camera input runs off it. Only a drag in progress keeps the camera and keys out.
            // DrawSelectionBox(Min, Avail);   // OFF for now: the selection's outline is to be your outline shader's (xlionrender_renderer), not a box
            const bool bGizmoDragging = ImGuizmo::IsUsingAny() || viewport_tools::handle::isActive();
            if (bGizmoInteracting) ImGui::Dummy(Avail);
            else                   ImGui::InvisibleButton("##LevelEditorViewport", Avail);
            if (!bGizmoDragging)
            {
                m_Camera.HandleInput();
                if (m_Camera.m_bReframe) FrameSelection();       // F (in Fly it switches to Orbit and frames) and the toolbar's F: the selection is what the camera frames
                m_Camera.DrawOverlay();

                // The Q/W/E/R tool keys are the Level/Viewport/Tool* actions (see session_actions: unavailable while the camera
                // flies - right mouse held - because xeditor_tools::camera::HandleInput reads Q/W/E for strafe/up-down then).
                // Esc finishes a viewport tool that is editing.
                if (ImGui::IsItemHovered() && !ImGui::GetIO().WantTextInput && !ImGui::IsMouseDown(ImGuiMouseButton_Right))
                {
                    m_ToolEditor.HandleHotkeys();
                    if (bFigureSelected && !bHasSelection && ImGui::IsKeyPressed(ImGuiKey_Delete, false)) m_ScaleRefs.RemoveSelected();
                }
            }

            if (!bGizmoInteracting)
            {
                // Click-to-select: CPU ray-pick against every rendered entity's rigid_body AABB
                // (xlionrender::Pick - xeditor_tools_picking.h under the hood, the same shared primitives
                // xskeleton.plugin's own PickWedge uses for bones). Gated on hover + not mid-orbit, same
                // shape as xskeleton_editor.h's own RenderViewport click handling. Routed through the
                // command/undo system (xscene_commands_selection.h), same as the Level Tree's own row
                // clicks, so Ctrl+Z undoes a viewport pick exactly like it undoes a tree-row pick.
                {
                    const bool bHovered  = ImGui::IsItemHovered();
                    const bool bOrbiting = ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
                    const bool bPlaying  = m_State.m_PlayState == xlevel::level_state::play_state::Playing;
                    const bool bPlayTool = bPlaying && m_PlayTool != 0;
                    if (bPlaying)
                    {   // the Play tools: the HUD line (which mode), then the left button is theirs (not in Game)
                        const ImVec2 Min = ImGui::GetItemRectMin();
                        const char* pText = play_tool_names_v[m_PlayTool];
                        const ImVec2 Sz = ImGui::CalcTextSize(pText);
                        ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(Min.x + 8, Min.y + 8), ImVec2(Min.x + 20 + Sz.x, Min.y + 14 + Sz.y), IM_COL32(0, 0, 0, 160), 4);
                        ImGui::GetWindowDrawList()->AddText(ImVec2(Min.x + 14, Min.y + 11), IM_COL32(255, 220, 120, 255), pText);
                        // the mouse's ray only while the mouse is really there: an unfocused window's mouse is -FLT_MAX (ImGui), and a ray
                        // through it is a square root of garbage (the Debug assert that closed Tomas's editor on every focus loss, 2026-11-19)
                        const ImVec2 Mouse = ImGui::GetIO().MousePos;
                        // keys, not the left button (Tomas 07:52Z: "left click does not work... make it into a keyboard key"): B (box) fires a box at
                        // the mouse, H (hand) held pulls the body under the mouse - keys no editor tool uses - with the mouse over the viewport, in any Play tool
                        const bool bOver = ImGui::IsMousePosValid(&Mouse) && ImGui::IsMouseHoveringRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), false) && !ImGui::GetIO().WantTextInput;
                        if (bOver)
                        {
                        const auto Eye = m_Camera.m_View.getPosition(), Dir = m_Camera.m_View.RayFromScreen(Mouse.x, Mouse.y).NormalizeSafeCopy();
                        if (ImGui::IsKeyPressed(ImGuiKey_B, false)) ShootBox(Eye, Dir);
                        if (m_pGameMgr)
                        {
                            auto& Ecs = xlioncore::Ecs(*m_pGameMgr);
                            if (ImGui::IsKeyPressed(ImGuiKey_H, false)) { float f = 0; m_bHandHeld = Ecs.HandGrab(Eye, Dir * 200.0f, f); m_HandDist = f * 200.0f; }
                            if (m_bHandHeld && ImGui::IsKeyDown(ImGuiKey_H)) Ecs.HandPull(Eye + Dir * m_HandDist, 8.0f);
                            else HandRelease();
                        }
                        }
                        else HandRelease();
                    }
                    if (!bPlayTool && bHovered && !bOrbiting && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                    {
                        const ImVec2 Mouse  = ImGui::GetIO().MousePos;
                        const auto   Origin = m_Camera.m_View.getPosition();

                        // A human figure under the mouse is picked first (it stands in front of what it is measured against)
                        const bool bFigure = m_ScaleRefs.Pick(ToolView, Mouse);
                        if (bFigure && bHasSelection) xeditor::Run(m_Undo, "ClearSelection");
                        const auto   Dir    = m_Camera.m_View.RayFromScreen(Mouse.x, Mouse.y);

                        // The ray pick (below, after the G-buffer's id): the grid is
                        // color-pass-only and is not in the entity pick set - but a ray through empty
                        // floor would still hit entity AABBs behind the ground. Cap MaxT at the
                        // y=0 plane so a closer grid hit clears selection instead of selecting through it.
                        float MaxT = std::numeric_limits<float>::max();
                        if (std::fabs(Dir.m_Y) > 1.0e-6f)
                        {
                            const float GroundT = -Origin.m_Y / Dir.m_Y;
                            if (GroundT > 1.0e-6f) MaxT = GroundT;
                        }
                        // The G-buffer prepass's id under the mouse first (xRenderEditor::PickPixel, gpu_pick_plan_2026-11-09.md): exact per pixel - a
                        // merged street the eye stands in, a skinned character. Nothing drawn there (the sky, a light, a text): the ray pick below. With
                        // context scenes (editing in context: never picked) the ray pick alone - it knows the roles
                        std::uint64_t Hit = xecs::component::entity::invalid_entity_v;
                        if (m_pRender && !bFigure)
                        {
                            role_sets Sets;
                            BuildRoleSets(*m_pGameMgr, m_State, Sets);
                            float Dist = 0.0f;
                            if (Sets.m_Context.empty()) Hit = m_pRender->PickPixel(m_pGameMgr.get(), static_cast<int>(Mouse.x - Min.x), static_cast<int>(Mouse.y - Min.y), &Dist);
                            if (Hit == xecs::component::entity::invalid_entity_v) Hit = PickWithRoles(Origin, Dir, MaxT);
                            else                                                         // (a lamp, a text, a primitive in front of that surface: it wins - they draw no id)
                            {
                                const float DirLen = Dir.Length();
                                const auto Front = m_pRender->PickNoMeshes(m_pGameMgr.get(), Origin, Dir, DirLen > 0.0f ? Dist / DirLen : Dist, xlionrender::view::SCENE);
                                if (Front != xecs::component::entity::invalid_entity_v) Hit = Front;
                            }
                        }

                        // Click again without moving (S1b, xeditor::pick_cycle): the entities behind the first, each found by a ray pick that starts
                        // where the last one's box ends (only while the mouse is still: one pick otherwise). ponytail: box exits, not mesh exits -
                        // an entity inside another's box is skipped; a per-hit list from the renderer if that is ever seen
                        if (Hit != xecs::component::entity::invalid_entity_v && m_pRender && !bFigure)
                        {
                            const auto All = m_PickCycle.Still(Mouse) && m_PickCycle.m_Last >= 0 ? PickBehind(Hit, Origin, Dir, MaxT) : std::vector<std::uint64_t>{ Hit };
                            std::vector<int> Ix(All.size()); for (int i = 0; i < int(All.size()); ++i) Ix[std::size_t(i)] = i;
                            Hit = All[std::size_t(m_PickCycle.Click(Ix, Mouse))];
                        }
                        else m_PickCycle.Click({}, Mouse);

                        xecs::scene::guid          HitScene{};
                        xecs::scene::permanent_id  HitId = xecs::scene::invalid_permanent_id_v;
                        if (Hit != xecs::component::entity::invalid_entity_v)
                        {
                            for (auto& SceneGuid : m_State.m_OpenScenes)
                            {
                                auto* pScene = m_pGameMgr->m_SceneMgr.Find(SceneGuid);
                                if (!pScene) continue;
                                if (auto It = pScene->m_RuntimeToLocal.find(Hit); It != pScene->m_RuntimeToLocal.end())
                                {
                                    HitScene = SceneGuid;
                                    HitId    = It->second;
                                    break;
                                }
                            }
                        }

                        const bool bCtrl  = ImGui::GetIO().KeyCtrl;
                        const bool bShift = ImGui::GetIO().KeyShift;
                        if (HitId != xecs::scene::invalid_permanent_id_v)
                        {
                            xeditor::Run(m_Undo, bCtrl
                                ? std::format("ToggleMultiSelect -Scene {} -Id {}", xscene::commands::FormatSceneGuid(HitScene), xscene::commands::FormatEntityId(HitId))
                                : std::format("Select -Scene {} -Id {}", xscene::commands::FormatSceneGuid(HitScene), xscene::commands::FormatEntityId(HitId)));
                        }
                        else if (!bCtrl && !bShift && !bFigure)
                        {
                            xeditor::Run(m_Undo, "ClearSelection");
                        }
                    }
                }
            }

            // Last, so it sits above the scene, the wireframes and the gizmo (a child window - while the
            // mouse is over it the viewport button isn't hovered, so no pick/orbit through it).
            m_ToolEditor.RenderOverlay(ToolView);
        }

        // What the Inspector shows while the Scene (the top row of the tree) is selected in a Scene Editor: the scene and the Game it works under. A Scene names no Game of its own: the editor borrows one (the Level's it
        // was opened from, or the project's only one), in memory; the Game of a Level is given to the Level.
        void RenderSceneView() noexcept
        {
            RefreshGameStatus();
            ImGui::SetNextWindowPos(ImVec2(18, 18), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(480, 500), ImGuiCond_FirstUseEver);
            if (ImGui::Begin(m_Names.m_Inspector))
            {
                std::string Name;
                xresource_editor::RemapGUIDToString(Name, xresource::full_guid{ m_State.m_CurrentScene.m_Instance, xecs::scene::type_guid_v });
                ImGui::Text("Scene  %s", Name.empty() ? "(unnamed)" : Name.c_str());
                ImGui::TextDisabled("%016llX", static_cast<unsigned long long>(m_State.m_CurrentScene.m_Instance.m_Value));
                ImGui::SeparatorText("Game");
                if (!m_GameStatus.m_Issue.empty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.45f, 0.42f, 1.0f));
                    ImGui::TextWrapped("%s", m_GameStatus.m_Issue.c_str());
                    ImGui::PopStyleColor();
                }
                else if (!m_GameStatus.m_UsingFrom.empty()) ImGui::TextWrapped("Works under the Game '%s', from %s (a Scene names none: the Level that has it gives it one).", m_GameStatus.m_Name.c_str(), m_GameStatus.m_UsingFrom.c_str());
            }
            ImGui::End();
        }

        // What the Inspector shows while the prefab (the top row of the tree) is selected in a Prefab Editor: the prefab, the Game it plays with (a combo: SetPrefabGame, undoable), whether that Game
        // can run what the prefab needs, and the scenes it is tested against (a Scene dropped here is brought in; a button takes it out).
        void RenderPrefabView() noexcept
        {
            RefreshGameStatus();
            ImGui::SetNextWindowPos(ImVec2(18, 18), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(480, 500), ImGuiCond_FirstUseEver);
            if (ImGui::Begin(m_Names.m_Inspector))
            {
                std::string Name;
                xresource_editor::RemapGUIDToString(Name, xlevel::PrefabResourceGuid(m_State));
                ImGui::Text("Prefab  %s", Name.empty() ? "(unnamed)" : Name.c_str());
                ImGui::TextDisabled("%016llX   %s", static_cast<unsigned long long>(m_State.m_CurrentPrefab.m_Instance.m_Value), m_State.isPlaying() ? "Stop to change the Game" : "");

                ImGui::SeparatorText("Game");
                ImGui::BeginDisabled(m_State.isPlaying());
                if (ImGui::BeginCombo("##PrefabGame", m_GameStatus.m_Name.c_str()))
                {
                    const auto Value = m_State.m_CurrentPrefab.m_Instance.m_Value;
                    if (ImGui::Selectable("(no Game)", !m_GameStatus.m_bNamed)) xeditor::Run(m_Undo, std::format("SetPrefabGame -Prefab {:016X}", Value));
                    for (const auto& [Game, GameName] : xlevel::commands::BuildAssetNameMap(xgame::type_guid_v))
                        if (ImGui::Selectable(GameName.c_str(), m_GameStatus.m_Game == Game))
                            xeditor::Run(m_Undo, std::format("SetPrefabGame -Prefab {:016X} -Game {:016X}{:016X}", Value, Game, xgame::type_guid_v.m_Value));
                    ImGui::EndCombo();
                }
                ImGui::EndDisabled();
                if (!m_GameStatus.m_Issue.empty())
                {
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.45f, 0.42f, 1.0f));
                    ImGui::TextWrapped("%s", m_GameStatus.m_Issue.c_str());
                    ImGui::PopStyleColor();
                    if (!m_GameStatus.m_UsingFrom.empty()) ImGui::TextDisabled("(no Game) - using %s from %s. Set a Game to keep this.", m_GameStatus.m_Name.c_str(), m_GameStatus.m_UsingFrom.c_str());
                }
                else if (!m_GameStatus.m_UsingFrom.empty()) ImGui::TextDisabled("(no Game) - using %s from %s. Set a Game to keep this.", m_GameStatus.m_Name.c_str(), m_GameStatus.m_UsingFrom.c_str());
                else if (m_GameStatus.m_bNamed) ImGui::TextDisabled("Plays with the Game '%s'.", m_GameStatus.m_Name.c_str());
                else ImGui::TextDisabled("No Game: this prefab has no scripts, components or systems of any module when it plays.");

                ImGui::SeparatorText("Context scenes");
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TextWrapped("Scenes brought in to test the prefab against: they play with it, they are never picked, edited or saved.");
                ImGui::PopStyleColor();
                const auto Contexts = m_State.m_ContextScenes;
                const auto Names    = xlevel::commands::BuildAssetNameMap(xecs::scene::type_guid_v);
                for (const auto& Context : Contexts)
                {
                    ImGui::PushID(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(Context.m_Instance.m_Value)));
                    const auto It = Names.find(Context.m_Instance.m_Value);
                    ImGui::BulletText("%s", It == Names.end() ? "(unnamed)" : It->second.c_str());
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Remove") && !m_State.isPlaying())
                        xeditor::RunQuery(m_Undo, std::format("RemoveContextScene -Scene {}", xscene::commands::FormatSceneGuid(Context)));
                    ImGui::PopID();
                }
                if (Contexts.empty()) ImGui::TextDisabled("None.");
                ImGui::Button("Drop a Scene here to bring it in", ImVec2(-FLT_MIN, 0.0f));
                if (ImGui::BeginDragDropTarget())
                {
                    if (const ImGuiPayload* pPayload = ImGui::AcceptDragDropPayload("DESCRIPTOR_GUID"))
                    {
                        const auto& Dropped = *reinterpret_cast<const xresource_editor::drag_and_drop_folder_payload_t*>(pPayload->Data);
                        if (Dropped.m_Source.m_Type == xecs::scene::type_guid_v)
                            xeditor::RunQuery(m_Undo, std::format("AddContextScene -Scene {}", xscene::commands::FormatSceneGuid(xecs::scene::guid{ .m_Instance = Dropped.m_Source.m_Instance })));
                    }
                    ImGui::EndDragDropTarget();
                }
            }
            ImGui::End();
        }

        // Recompile-check completion + the deferred "Stop" click. MUST run at a clean top-of-frame point, never
        // nested inside an active ImGui frame (a Game.dll reload/Stop tears the whole world down and rebuilds
        // it - confirmed empirically in the original port that doing this from inside an active ImGui frame,
        // e.g. a menu-bar scope, corrupts ImGui's window-stack bookkeeping). Render() below always runs AFTER
        // xgpu::tools::imgui::BeginRendering() has already started the frame (it is called from
        // open_resource_editors::RenderAll(), itself called from mid-frame), so these two cannot live there -
        // the shell calls this once, before BeginRendering, exactly where LevelEditor_AppFrame.h's own
        // PollGameReload/deferred-Stop calls always ran.
        void OnResourceUpdated(xresource::full_guid Guid) noexcept
        {
            if (m_pEcs) m_pEcs->MarkResourceUpdated(Guid.m_Type.m_Value, Guid.m_Instance.m_Value);
        }

        void PumpBeforeFrame() noexcept
        {
            xlevel::PollGameReload(m_CmdContext, m_GamePlugin, [this](xecs::game_mgr::instance& GameMgr) noexcept { RegisterHostComponents(GameMgr); }, m_SeenBuildSeq);

            // Scenes another Level editor saved while this one had them open (read-only here): reload them from disk.
            if (!m_State.m_ScenesToReload.empty() && !m_State.isPlaying())
            {
                auto Reload = std::move(m_State.m_ScenesToReload);
                m_State.m_ScenesToReload.clear();
                for (auto& SceneGuid : Reload)
                {
                    if (std::find(m_State.m_OpenScenes.begin(), m_State.m_OpenScenes.end(), SceneGuid) == m_State.m_OpenScenes.end()) continue;
                    xscene::CloseScene(*m_pGameMgr, m_State, SceneGuid);
                    xscene::OpenScene(*m_pGameMgr, m_State, xlevel::SceneResourceGuid(SceneGuid));
                }
                m_State.m_bEntityInspectorDirty = true;
            }

            // Nothing unsaved (a save, or undoing back to it) means this editor edits nothing: its Scene locks go.
            if (!xlevel::HasUnsavedDocumentChanges(m_State, m_Undo))
                if (auto* pHost = xeditor::host::current())
                    if (auto* pMe = xlevel::FindHostSession(m_Undo)) xlevel::ReleaseLevelEditAccess(*pHost, *pMe, m_State);

            // A Prefab Editor that has just opened its document selects the prefab's root once it is loaded.
            if (m_State.m_bSelectRootPending && xlevel::SelectPrefabRootIfNone(*m_pGameMgr, m_State)) m_State.m_bSelectRootPending = false;

            // Closing the Level closes its editor (the shell drops it at the start of the next frame).
            if (m_bOpenRequested && !m_State.HasDocument() && m_State.m_OpenScenes.empty() && !m_State.m_bAwaitingSaveBeforeClose)
                m_bOpen = false;

            if (m_State.m_bPlayWorldRebuildRequested)
            {
                m_State.m_bPlayWorldRebuildRequested = false;
                m_pEcs->DestroyWorld();
                CreateWorld();
                xlioncore::Ecs(*m_pGameMgr).EnableBuilders(true);
                RestoreWorld(xlevel::persist_mode::RestoreFromV1);
                xlevel::FinishEnterPlaying(m_CmdContext);
            }

            if (m_State.m_bStopRequested)
            {
                m_State.m_bStopRequested = false;
                StopPlay(m_State.m_PendingKeepTweaksCommands);
                m_State.m_PendingKeepTweaksCommands.clear();
            }
        }

        // True when the window the user is working in (keyboard/nav focus) is one of this editor's own panels.
        bool IsOneOfMyWindowsFocused() const noexcept
        {
            ImGuiWindow* pNav = ImGui::GetCurrentContext() ? ImGui::GetCurrentContext()->NavWindow : nullptr;
            if (pNav == nullptr) return false;
            for (const char* pName : { m_Names.m_Editor, m_Names.m_LevelTree, m_Names.m_Inspector, m_Names.m_SystemRegistry })
                if (ImGuiWindow* pMine = ImGui::FindWindowByName(pName); pMine && (pNav == pMine || pNav->RootWindow == pMine)) return true;
            return false;
        }

        // ---- The whole tool window: dockspace, panels, modals, the Play tick gate. ----
        // A peer root like Texture's own document_editor::Render(), but hand-implemented (not
        // xeditor::document_editor<T_DOC>) because a Level's own dockspace/panel shape (Level Tree + Inspector +
        // System Registry inside a further-nested dockspace, not a flat panel list) and always-open,
        // never-per-Guid-instanced lifecycle don't fit that template - see this file's own top comment.
        void Render() noexcept override
        {
            auto* pHost = xeditor::host::current();

            // Whichever editor the user last touched is the one the commands that name no Level act on.
            if (IsOneOfMyWindowsFocused()) SetActiveLevelContext(&m_CmdContext);

            // Make this editor's actions live in its windows (the viewport window also makes Level/Viewport/... live).
            if (auto* pCtx = ActionContext())
            {
                pCtx->ScopeWindow(ImGui::FindWindowByName(m_Names.m_Editor),    m_Actions, "Viewport", "Entity");
                pCtx->ScopeWindow(ImGui::FindWindowByName(m_Names.m_LevelTree), m_Actions, "Entity");
                pCtx->GesturesWindow(ImGui::FindWindowByName(m_Names.m_Editor),    "Viewport", gestures::viewport);
                pCtx->GesturesWindow(ImGui::FindWindowByName(m_Names.m_LevelTree), "Level tree", gestures::tree);
                for (const char* pName : { m_Names.m_Inspector, m_Names.m_SystemRegistry })
                    pCtx->ScopeWindow(ImGui::FindWindowByName(pName), m_Actions);
            }

            std::string LevelTabName;
            if (m_State.isSceneEditor())
                xresource_editor::RemapGUIDToString(LevelTabName, xresource::full_guid{ m_State.m_CurrentScene.m_Instance, xecs::scene::type_guid_v });
            else if (m_State.isPrefabEditor())
                xresource_editor::RemapGUIDToString(LevelTabName, xlevel::PrefabResourceGuid(m_State));
            else if (!m_State.m_CurrentLevel.empty())
                xresource_editor::RemapGUIDToString(LevelTabName, xresource::full_guid{ m_State.m_CurrentLevel.m_Instance, m_State.m_CurrentLevel.m_Type });
            else
                LevelTabName = "Level";

            xresource::full_guid LevelDockGuid{};
            if (m_State.isSceneEditor())
                LevelDockGuid = xresource::full_guid{ m_State.m_CurrentScene.m_Instance, xecs::scene::type_guid_v };
            else if (m_State.isPrefabEditor())
                LevelDockGuid = xlevel::PrefabResourceGuid(m_State);
            else if (!m_State.m_CurrentLevel.empty())
            {
                LevelDockGuid.m_Instance = m_State.m_CurrentLevel.m_Instance;
                LevelDockGuid.m_Type     = xecs::level::type_guid_v;
            }

            if (m_State.m_bAwaitingSaveBeforeClose) m_State.m_bLevelEditorOpen = true;

            // Level is a permanent, singleton tool (opened once at process startup, never destroyed like a
            // per-Guid Texture tab - see this file's own top comment) - resource_editor::m_bOpen therefore stays
            // true for the object's whole life; m_State.m_bLevelEditorOpen (unchanged from the old app-owned
            // model) is what actually drives whether the peer tab/dockspace is shown.
            const bool bSkipLevelPeer = !m_State.m_bLevelEditorOpen && !m_State.HasDocument()
                && m_State.m_OpenScenes.empty() && !m_State.m_bAwaitingSaveBeforeClose;

            bool bParentEditorVisible = false;
            if (!bSkipLevelPeer)
            {
                bool bTabOpen = m_State.m_bLevelEditorOpen;
                // Focus() (OpenLevel of an open Level or a newly opened one): its tab to the front - what CaptureWindow then shows
                if (m_bRequestFocus) { ImGui::SetNextWindowFocus(); m_bRequestFocus = false; }
                bParentEditorVisible = xlevel::editor_tabs::RenderLevelEditorDockspace(
                    [this]() { RenderParentEditorToolbar(); }, m_Names,
                    LevelTabName.c_str(), m_pDevice, isScene() ? xecs::scene::type_guid_v : isPrefab() ? xecs::prefab::type_guid_v : xecs::level::type_guid_v, LevelDockGuid, &bTabOpen);
                if (!bTabOpen)
                {
                    xlevel::RequestCloseLevel(*m_pGameMgr, m_State, m_Undo);
                    m_State.m_bLevelEditorOpen = m_State.m_bAwaitingSaveBeforeClose || m_State.HasDocument() || !m_State.m_OpenScenes.empty();
                }
                else
                {
                    m_State.m_bLevelEditorOpen = true;
                }
            }

            if (bParentEditorVisible)
            {
                xlevel::RenderKeepTweaksModal(m_CmdContext, ModalCenter());
                // NOTE: the original (LevelEditor_AppFrame.h) passed the shell's separate workspace xundo::system
                // (LevelEditorUndo) here, not the Level session's own - a pre-existing mismatch against how
                // CmdRemoveSceneDependency is actually registered (see LevelEditor_CommandSet.h: Level, not
                // Workspace). Passing m_Undo is what stage (c)'s command split makes correct; not yet exercised
                // since nothing opens this session before stage (b).
                xlevel::RenderRemoveDependencyConfirmModal(m_Undo, ModalCenter());
                xlevel::RenderSaveBeforeCloseModal(*m_pGameMgr, m_State, m_Undo, ModalCenter());

                if (m_State.m_bPendingStartGameReloadAfterOpen)
                {
                    m_State.m_bPendingStartGameReloadAfterOpen = false;
#if defined(XECS_BUILD_SHARED)
                    xlevel::StartGameReload(m_GamePlugin);
#endif
                }

                // Ctrl+S / Ctrl+Z / Ctrl+Y are the Level/Save, Undo and Redo actions (see session_actions): resolved once a frame by
                // the host's ximgui::actions::context, only while one of this editor's windows has the focus.
            }

            if (m_State.m_PlayState == xlevel::level_state::play_state::Playing)
            {
                m_pEcs->Run();
                m_Game.m_Input = {};                     // (used once: a viewport that is not drawn next frame leaves no key held)
                if (m_State.m_bStepOneFrame)
                {
                    m_State.m_bStepOneFrame = false;
                    m_State.m_PlayState = xlevel::level_state::play_state::Paused;
                }
            }
            else if (m_State.m_PlayState == xlevel::level_state::play_state::Paused && m_State.m_bStepOneFrame)
            {
                m_State.m_bStepOneFrame = false;
                m_pEcs->StepOnce();                      // exactly one fixed step (1/60 s), whatever the speed
            }

            // Asset-open routing (a Level or Scene double-clicked/dropped from the browser) stays wired by the
            // shell's WireAssetBrowser (source/Editors/LevelEditor/extensions/asset_browser/), which reaches this
            // singleton session's m_pGameMgr/m_State/m_Undo directly the same way it always reached app::'s own -
            // see that file's own comment. A cleaner plugin-registered callback (per the "What moves where"
            // table) is left for a later pass; not required for this stage's compile-and-behave-identically bar.

            if (bParentEditorVisible)
            {
                // Read-only is per Scene: the selected entity's Scene may be owned by another Level editor (see
                // TryGateLevelMutation). The Level Tree marks every such Scene itself.
                const bool bSelectedLocked = xlevel::IsSceneLockedByOther(m_CmdContext, m_State.m_SelectedEntityScene);
                m_bLevelWritable = !bSelectedLocked;
                const std::string ReadOnlyReason = bSelectedLocked
                    ? std::format("Read-only: this Scene is being edited in {}", xlevel::SceneOwnerName(m_State.m_SelectedEntityScene))
                    : std::string{};

                xlevel::editor_tabs::SetNextLevelEditorToolClass();
                xlevel::RenderLevelTreePanel(m_CmdContext, m_Names.m_LevelTree, m_Undo);
                m_State.m_bRenameRequested = false;      // F2 was offered to the tree this frame; a request that found no selected row is dropped, not kept for later

                xlevel::editor_tabs::SetNextLevelEditorToolClass();
                // The Level selected in the Level Tree: the Inspector tab shows the Level's own properties (its Game, its scenes) instead of an entity's
                if (m_State.m_bRootSelected && !m_State.m_CurrentLevel.empty()) m_LevelView.Render(m_CmdContext, m_Names.m_Inspector);
                else if (m_State.m_bRootSelected && m_State.isPrefabEditor())   RenderPrefabView();
                else if (m_State.m_bRootSelected && m_State.isSceneEditor())    RenderSceneView();
                else                                                            xscene::RenderEntityPropertiesPanel(m_CmdContext, m_Names.m_Inspector, m_EntityInspector, m_InspectorBridge, bSelectedLocked, ReadOnlyReason.c_str());

                xlevel::editor_tabs::SetNextLevelEditorToolClass();
                xlevel::RenderSystemRegistryPanel(*m_pGameMgr, m_State, m_Undo, m_GamePlugin.m_Display, m_Names.m_SystemRegistry);

                ImGui::SetNextWindowPos(ImVec2(250.0f, 90.0f), ImGuiCond_FirstUseEver);
                ImGui::SetNextWindowSize(ImVec2(1050.0f, 480.0f), ImGuiCond_FirstUseEver);
                ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
                { static const char* s_pRect = std::getenv("XLION_EDITORVIEW_RECT");     // (tests only, item 150: the Editor window put there, undocked)
                  float r[4]; if (s_pRect && std::sscanf(s_pRect, "%f,%f,%f,%f", &r[0], &r[1], &r[2], &r[3]) == 4) { const ImVec2 O = ImGui::GetMainViewport()->Pos; ImGui::SetNextWindowPos(ImVec2(O.x + r[0], O.y + r[1]), ImGuiCond_Always); ImGui::SetNextWindowSize(ImVec2(r[2], r[3]), ImGuiCond_Always); ImGui::SetNextWindowDockID(0, ImGuiCond_Always); } }
                xlevel::editor_tabs::SetNextLevelEditorToolClass();
                if (m_bFocusEditor) { ImGui::SetNextWindowFocus(); m_bFocusEditor = false; }     // (set by the Game window when the game stops: the Editor view comes to the front, selected)
                const bool bEditorShown = ImGui::Begin(m_Names.m_Editor);
                m_EditorCenter  = xeditor::EditorRect().GetCenter();         // the middle of this Level's editor: where its modals open (they are drawn from the top level, with no panel to ask)
                m_bEditorCenter = true;
                if (bEditorShown)
                {
                    ximgui::toolbar::RenderToolbarHost(m_EditorToolbarHost, ImGui::GetContentRegionAvail(),
                        [this](const char* Name, ximgui::toolbar::axis Axis) { RenderEditorToolbar(Name, Axis); },
                        [this]() { RenderViewport(); });
                }
                ImGui::End();
                ImGui::PopStyleVar();
                RenderGameWindow();

                xlevel::RenderReloadCompatibilityModal(m_CmdContext, ModalCenter());
            }
        }

        // What the shell keeps for this editor (its by-name commands). Declared last so it is destroyed first.
        std::shared_ptr<void> m_ShellCommands;
    };

    // ---- session_actions: the bodies. Same conditions and calls the hand-written key checks / toolbar lambdas had. ----
    inline const char* session_actions::WhyNoSave() const noexcept
    {
        if (S().m_State.isPlaying()) return "not while playing";
        if (!S().m_State.HasDocument() && S().m_State.m_OpenScenes.empty()) return "nothing is open";
        if (!xlevel::HasUnsavedDocumentChanges(S().m_State, S().m_Undo)) return "no changes to save";
        return nullptr;
    }
    inline void session_actions::Save() noexcept
    {
        if (!xlevel::LossyDocumentProblem(*S().m_pGameMgr, S().m_State).empty()) { (void)xlevel::SaveEverything(*S().m_pGameMgr, S().m_State); return; }     // refused (it toasts why): did not load whole, stays unsaved
        if (!xlevel::SaveEverything(*S().m_pGameMgr, S().m_State) && S().m_State.isPrefabEditor()) return;      // the prefab was not saved (it breaks a rule of a prefab): it stays unsaved
        xlevel::MarkDocumentClean(S().m_State, S().m_Undo);
    }
    inline void session_actions::SaveAll() noexcept { (void)xeditor::SaveAllNow(); }

    inline const char* session_actions::WhyNoUndo() const noexcept
    {
        if (S().m_State.isPlaying()) return "not while playing";
        if (S().m_Undo.GetUndoIndex() <= 0) return "nothing to undo";
        return nullptr;
    }
    inline void session_actions::Undo() noexcept { if (xlevel::MayUndoRedo(S().m_Undo, false)) S().m_Undo.Undo(); }

    inline const char* session_actions::WhyNoRedo() const noexcept
    {
        if (S().m_State.isPlaying()) return "not while playing";
        if (S().m_Undo.GetUndoIndex() >= static_cast<int>(S().m_Undo.GetHistoryCount())) return "nothing to redo";
        return nullptr;
    }
    inline void session_actions::Redo() noexcept { if (xlevel::MayUndoRedo(S().m_Undo, true)) S().m_Undo.Redo(); }

    // The selected entity (the primary selection), and whether its Scene may be edited from here.
    inline const char* session_actions::WhyNoDelete() const noexcept
    {
        const auto& St = S().m_State;
        if (St.m_SelectedEntityId == xecs::scene::invalid_permanent_id_v) return "nothing selected";
        if (xlevel::IsSceneLockedByOther(S().m_CmdContext, St.m_SelectedEntityScene)) return "its Scene is being edited by another Level";
        return nullptr;
    }
    inline void session_actions::Delete() noexcept
    {
        const auto& St = S().m_State;
        xeditor::Run(S().m_Undo, std::format("DeleteEntity -Scene {} -Id {}", xscene::commands::FormatSceneGuid(St.m_SelectedEntityScene), xscene::commands::FormatEntityId(St.m_SelectedEntityId)));
    }

    inline const char* session_actions::WhyNoRename() const noexcept
    {
        if (S().m_State.isPlaying()) return "not while playing";
        return WhyNoDelete();                // same needs: a selected entity in a Scene this Level may edit
    }
    inline void session_actions::Rename() noexcept { S().m_State.m_bRenameRequested = true; }

    inline const char* session_actions::WhyNoPlay() const noexcept
    {
        using play_state = level_state::play_state;
        if (S().m_State.m_PlayState == play_state::Playing) return "already playing";
        auto* pHost = xeditor::host::current();
        if (const auto* pGate = pHost ? pHost->find<play_gate>() : nullptr; pGate && pGate->m_IsBuilding(S().m_CmdContext)) return "Game.dll is building";
        return nullptr;
    }
    inline void session_actions::Play() noexcept { (void)RequestPlay(S().m_CmdContext); }

    inline const char* session_actions::WhyNoStop() const noexcept
    {
        return S().m_State.m_PlayState == level_state::play_state::Stopped ? "not playing" : nullptr;
    }
    inline void session_actions::Stop() noexcept { (void)RequestStop(S().m_CmdContext, std::nullopt); }

    inline const char* session_actions::WhyNoTool() const noexcept { return ImGui::IsMouseDown(ImGuiMouseButton_Right) ? "the camera is flying" : nullptr; }
    inline void session_actions::ToolSelect() noexcept { S().SetSceneTool(0); }
    inline void session_actions::ToolMove()   noexcept { S().SetSceneTool(1); }
    inline void session_actions::ToolRotate() noexcept { S().SetSceneTool(2); }
    inline void session_actions::ToolScale()  noexcept { S().SetSceneTool(3); }

    // Same shape as xmaterial_editor.h's own g_Registration.
    inline const xeditor::auto_register_resource_editor g_Registration
    { xecs::level::type_guid_v
    , [](xresource::full_guid Guid, xresource_editor::library::guid LibraryGuid, xgpu::device* pDevice) -> std::unique_ptr<xeditor::resource_editor>
      { return std::make_unique<session>(Guid, LibraryGuid, pDevice); }
    };

    // The Prefab Editor (prefabs_plan.md, phase 5): the same editor with a prefab as its document, opened by a double click on a Prefab in the Asset Browser or by OpenPrefab.
    inline const xeditor::auto_register_resource_editor g_PrefabRegistration
    { xecs::prefab::type_guid_v
    , [](xresource::full_guid Guid, xresource_editor::library::guid LibraryGuid, xgpu::device* pDevice) -> std::unique_ptr<xeditor::resource_editor>
      { return std::make_unique<session>(Guid, LibraryGuid, pDevice); }
    };

    // The Scene Editor (documentation/Editors/prefabs_plan.md): the same editor with a Scene as its document, opened by a double click on a Scene in the Asset Browser or by OpenScene.
    inline const xeditor::auto_register_resource_editor g_SceneRegistration
    { xecs::scene::type_guid_v
    , [](xresource::full_guid Guid, xresource_editor::library::guid LibraryGuid, xgpu::device* pDevice) -> std::unique_ptr<xeditor::resource_editor>
      { return std::make_unique<session>(Guid, LibraryGuid, pDevice); }
    };
}

#endif // XLEVEL_SESSION_H

