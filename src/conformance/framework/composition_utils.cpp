// Copyright (c) 2019-2026 The Khronos Group Inc.
//
// SPDX-License-Identifier: Apache-2.0
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "composition_utils.h"

#include "RGBAImage.h"
#include "autoskip.h"
#include "conformance_framework.h"
#include "conformance_options.h"
#include "conformance_utils.h"
#include "graphics_plugin.h"
#include "swapchain_image_data.h"
#include "utilities/event_reader.h"
#include "utilities/throw_helpers.h"
#include "utilities/types_and_constants.h"

#include <catch2/catch_test_macros.hpp>
#include <openxr/openxr.h>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>

using namespace std::chrono_literals;

namespace Conformance
{
    RGBAImage CreateTextImage(int32_t width, int32_t height, const char* text, int32_t fontHeight, WordWrap wordWrap)
    {
        constexpr int FontPaddingPixels = 4;
        constexpr int BorderPixels = 2;
        constexpr int InsetPixels = BorderPixels + FontPaddingPixels;

        RGBAImage image(width, height);
        image.DrawRect(0, 0, image.width, image.height, {0, 0, 0, 0.5f});
        image.DrawRectBorder(0, 0, image.width, image.height, BorderPixels, {1, 1, 1, 1});
        image.PutText(XrRect2Di{{InsetPixels, InsetPixels}, {image.width - InsetPixels * 2, image.height - InsetPixels * 2}}, text,
                      fontHeight, {1, 1, 1, 1}, wordWrap);
        return image;
    }

    XrPath StringToPath(XrInstance instance, const std::string& pathStr)
    {
        XrPath path;
        XRC_CHECK_THROW_XRCMD(xrStringToPath(instance, pathStr.c_str(), &path));
        return path;
    }

    using UpdateLayers = std::function<void(const XrFrameState&)>;
    using EndFrame = std::function<bool(const XrFrameState&)>;

    bool RenderLoop::IterateFrame()
    {
        XrFrameState frameState{XR_TYPE_FRAME_STATE};
        XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
        XRC_CHECK_THROW_XRCMD(xrWaitFrame(m_session, &waitInfo, &frameState));

        m_lastPredictedDisplayTime.store(frameState.predictedDisplayTime);

        XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
        XRC_CHECK_THROW_XRCMD(xrBeginFrame(m_session, &beginInfo));
        return m_endFrame(frameState);
    }

    void RenderLoop::Loop(bool autoSkip)
    {
        AutoSkipTimeoutHandler autoSkipTimeout(Options::Get().autoSkipTimeout);

        CHECK_NOTHROW([&]() {
            while (IterateFrame()) {

                if (autoSkip && autoSkipTimeout.ProcessInsideLoopAndWarn()) {
                    break;
                }
            }
        }());
    }

    XrTime RenderLoop::GetLastPredictedDisplayTime() const
    {
        return m_lastPredictedDisplayTime.load();
    }

    InteractionManager::InteractionManager(XrInstance instance, XrSession session) : m_instance(instance), m_session(session)
    {
    }

    void InteractionManager::AddActionBindings(XrPath interactionProfile, std::vector<XrActionSuggestedBinding> bindings)
    {
        m_bindings.insert({interactionProfile, {}});
        auto& vec = m_bindings.at(interactionProfile);
        vec.insert(vec.end(), bindings.begin(), bindings.end());

        // Keep track of the order interaction profiles were used. Apps do not need to do this, but some conformance tests need it
        if (std::find(m_bindingsOrder.begin(), m_bindingsOrder.end(), interactionProfile) == m_bindingsOrder.end()) {
            m_bindingsOrder.push_back(interactionProfile);
        }
    }

    void InteractionManager::AddActionSet(XrActionSet actionSet)
    {
        m_actionSets.push_back(actionSet);
    }

    void InteractionManager::AddDefaultActions(XrInstance instance)
    {

        if (m_actionSet != XR_NULL_HANDLE) {
            throw std::logic_error(
                "CTS bug: InteractionManager::AddDefaultActions called twice. Note that InteractiveLayerManager calls it in its constructor.");
        }

        XrActionSetCreateInfo actionSetInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
        strcpy(actionSetInfo.actionSetName, "interaction_test");
        strcpy(actionSetInfo.localizedActionSetName, "Interaction Test");
        XRC_CHECK_THROW_XRCMD(xrCreateActionSet(instance, &actionSetInfo, &m_actionSet));

        AddActionSet(m_actionSet);

        XrActionCreateInfo actionInfo{XR_TYPE_ACTION_CREATE_INFO};
        actionInfo.actionType = XR_ACTION_TYPE_BOOLEAN_INPUT;
        strcpy(actionInfo.actionName, "interaction_manager_select");
        strcpy(actionInfo.localizedActionName, "Interaction Manager Select");
        XRC_CHECK_THROW_XRCMD(xrCreateAction(m_actionSet, &actionInfo, &m_select));

        strcpy(actionInfo.actionName, "interaction_manager_menu");
        strcpy(actionInfo.localizedActionName, "Interaction Manager Menu");
        XRC_CHECK_THROW_XRCMD(xrCreateAction(m_actionSet, &actionInfo, &m_menu));

        XrPath simpleInteractionProfile = StringToPath(instance, "/interaction_profiles/khr/simple_controller");
        AddActionBindings(simpleInteractionProfile, {{
                                                        {m_select, StringToPath(instance, "/user/hand/left/input/select/click")},
                                                        {m_select, StringToPath(instance, "/user/hand/right/input/select/click")},
                                                        {m_menu, StringToPath(instance, "/user/hand/left/input/menu/click")},
                                                        {m_menu, StringToPath(instance, "/user/hand/right/input/menu/click")},
                                                    }});
    }

    void InteractionManager::AttachActionSets(std::vector<XrPath>* assertInteractionProfilePathOrder /* = nullptr*/)
    {
        // Some tests rely on controlling the order of suggestInteractionProfile, this is a validity check of that ordering
        if (assertInteractionProfilePathOrder) {
            REQUIRE((*assertInteractionProfilePathOrder).size() == m_bindingsOrder.size());
            REQUIRE(std::equal(m_bindingsOrder.begin(), m_bindingsOrder.end(), (*assertInteractionProfilePathOrder).begin()));
        }

        for (const auto& interactionProfile : m_bindingsOrder) {
            const auto& bindings = m_bindings.at(interactionProfile);
            XrInteractionProfileSuggestedBinding suggestedBindings{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
            suggestedBindings.interactionProfile = interactionProfile;
            suggestedBindings.suggestedBindings = bindings.data();
            suggestedBindings.countSuggestedBindings = (uint32_t)bindings.size();
            XRC_CHECK_THROW_XRCMD(xrSuggestInteractionProfileBindings(m_instance, &suggestedBindings));
        }

        if (!m_actionSets.empty()) {
            XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
            attachInfo.actionSets = m_actionSets.data();
            attachInfo.countActionSets = (uint32_t)m_actionSets.size();
            XRC_CHECK_THROW_XRCMD(xrAttachSessionActionSets(m_session, &attachInfo));
        }
    }

    void InteractionManager::SyncActions(XrPath subactionPath)
    {
        SyncActions({subactionPath});
    }

    void InteractionManager::SyncActions(const std::initializer_list<XrPath>& subactionPaths)
    {
        std::vector<XrActiveActionSet> activeActionSets;
        for (XrPath subactionPath : subactionPaths) {
            for (auto& actionSet : m_actionSets) {
                XrActiveActionSet activeSet{actionSet, subactionPath};
                activeActionSets.emplace_back(activeSet);
            }
        }
        XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
        syncInfo.countActiveActionSets = uint32_t(activeActionSets.size());
        syncInfo.activeActionSets = activeActionSets.data();
        XRC_CHECK_THROW_XRCMD(xrSyncActions(m_session, &syncInfo));
    }

    CompositionHelper::CompositionHelper(
        const char* testName, const FeatureSet& featureSet,
        EnvironmentBlendModePreference environmentBlendModePreference /* = EnvironmentBlendModePreference::PreferRuntimeDefault */)
    {
        m_primaryViewType = Options::Get().viewConfigurationValue;

        XrInstance instanceRaw{XR_NULL_HANDLE_CPP};
        XRC_CHECK_THROW_XRCMD(CreateBasicInstance(&instanceRaw, featureSet, true));
        m_instanceOwned.adopt(instanceRaw);
        m_instance = instanceRaw;
        SharedInit(testName, environmentBlendModePreference);
    }

    CompositionHelper::CompositionHelper(const char* testName, EnvironmentBlendModePreference environmentBlendModePreference)
    {
        m_primaryViewType = Options::Get().viewConfigurationValue;

        const std::vector<const char*> additionalEnabledExtensions;

        XrInstance instanceRaw{XR_NULL_HANDLE_CPP};
        XRC_CHECK_THROW_XRCMD(CreateBasicInstance(&instanceRaw, true, additionalEnabledExtensions));
        m_instanceOwned.adopt(instanceRaw);
        m_instance = instanceRaw;
        SharedInit(testName, environmentBlendModePreference);
    }

    CompositionHelper::CompositionHelper(
        const char* testName, const std::vector<const char*>& additionalEnabledExtensions,
        EnvironmentBlendModePreference environmentBlendModePreference /* = EnvironmentBlendModePreference::PreferRuntimeDefault */)
    {
        m_primaryViewType = Options::Get().viewConfigurationValue;

        XrInstance instanceRaw{XR_NULL_HANDLE_CPP};
        XRC_CHECK_THROW_XRCMD(CreateBasicInstance(&instanceRaw, true, additionalEnabledExtensions));
        m_instanceOwned.adopt(instanceRaw);
        m_instance = instanceRaw;
        SharedInit(testName, environmentBlendModePreference);
    }

    CompositionHelper::CompositionHelper(
        const char* testName, XrInstance instance, XrViewConfigurationType viewConfigType, bool skipOnUnsupportedViewType /* = false */,
        EnvironmentBlendModePreference environmentBlendModePreference /* = EnvironmentBlendModePreference::PreferRuntimeDefault */)
        : m_instance(instance), m_primaryViewType(viewConfigType)
    {
        if (viewConfigType == 0) {
            m_primaryViewType = Options::Get().viewConfigurationValue;
        }
        SharedInit(testName, environmentBlendModePreference, skipOnUnsupportedViewType);
    }

    void CompositionHelper::SharedInit(const char* testName, EnvironmentBlendModePreference environmentBlendModePreference,
                                       bool skipOnUnsupportedViewType /* = false */)
    {

        m_eventQueue = std::unique_ptr<EventQueue>(new EventQueue(m_instance));
        m_privateEventReader = std::unique_ptr<EventReader>(new EventReader(*m_eventQueue));

        auto& globalData = GetGlobalData();

        // This will set up the graphics plugin, if applicable.
        XRC_CHECK_THROW_XRCMD(CreateBasicSession(m_instance, &m_systemId, &m_session));
        std::shared_ptr<IGraphicsPlugin> graphicsPlugin;
        if (globalData.IsUsingGraphicsPlugin()) {
            graphicsPlugin = globalData.GetGraphicsPlugin();
        }

        // This will call ShutdownDevice if we leave this function before completing it successfully.
        GraphicsPluginShutdownDeviceOnScopeExit pluginShutdown{graphicsPlugin.get()};

        if (skipOnUnsupportedViewType) {
            uint32_t viewCount = 0;
            REQUIRE(XR_SUCCESS == xrEnumerateViewConfigurations(m_instance, m_systemId, 0, &viewCount, nullptr));
            std::vector<XrViewConfigurationType> runtimeViewTypes(viewCount);
            REQUIRE(XR_SUCCESS == xrEnumerateViewConfigurations(m_instance, m_systemId, viewCount, &viewCount, runtimeViewTypes.data()));
            if (std::find(runtimeViewTypes.begin(), runtimeViewTypes.end(), m_primaryViewType) == runtimeViewTypes.end()) {
                xrDestroySession(m_session);

                SKIP("View type not supported by runtime");
            }
        }

        XRC_CHECK_THROW_XRCMD(
            xrEnumerateViewConfigurationViews(m_instance, m_systemId, m_primaryViewType, 0, &m_projectionViewCount, nullptr));

        m_interactionManager = std::make_unique<InteractionManager>(m_instance, m_session);

        std::vector<int64_t> swapchainFormats;
        {
            uint32_t countOutput;
            XRC_CHECK_THROW_XRCMD(xrEnumerateSwapchainFormats(m_session, 0, &countOutput, nullptr));
            if (countOutput != 0) {
                swapchainFormats.resize(countOutput);
                XRC_CHECK_THROW_XRCMD(
                    xrEnumerateSwapchainFormats(m_session, (uint32_t)swapchainFormats.size(), &countOutput, swapchainFormats.data()));
            }
        }

        if (globalData.IsUsingGraphicsPlugin()) {
            m_defaultColorFormat = graphicsPlugin->SelectColorSwapchainFormat(true, swapchainFormats);
            m_defaultDepthFormat = graphicsPlugin->SelectDepthSwapchainFormat(false, swapchainFormats);
        }
        else {
            m_defaultColorFormat = static_cast<uint64_t>(-1);
            m_defaultDepthFormat = static_cast<uint64_t>(-1);
        }

        m_viewSpace = CreateReferenceSpace(XR_REFERENCE_SPACE_TYPE_VIEW, XrPosef{{0, 0, 0, 1}, {0, 0, 0}});

        {
            constexpr int TitleFontHeightPixels = 32;
            RGBAImage image = CreateTextImage(512, 44, testName, TitleFontHeightPixels, WordWrap::Disabled);

            m_testNameQuad.layerFlags |= XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            m_testNameQuad.size.width = 0.75f;
            m_testNameQuad.size.height = m_testNameQuad.size.width * image.height / image.width;
            m_testNameQuad.pose = XrPosef{{0, 0, 0, 1}, {0, 0.4f, -1}};
            m_testNameQuad.space = m_viewSpace;
            m_testNameQuad.subImage = MakeDefaultSubImage(CreateStaticSwapchainImage(image));
        }

        // Set the environment blend mode initially according to the caller's preference.
        SetDefaultEnvironmentBlendMode(environmentBlendModePreference);

        // Leave the graphics plugin running if we make it to the end.
        pluginShutdown.Release();
    }

    CompositionHelper::~CompositionHelper()
    {
        for (XrSpace space : m_spaces) {
            xrDestroySpace(space);
        }
        m_spaces.clear();

        // All submitted graphics API commands that refer to swapchain
        // must have completed execution before calling xrDestroySwapchain.
        if (GetGlobalData().IsUsingGraphicsPlugin()) {
            GetGlobalData().graphicsPlugin->Flush();
        }

        for (auto swapchain : m_createdSwapchains) {
            xrDestroySwapchain(swapchain.first);
        }
        m_createdSwapchains.clear();

        XRC_CHECK_THROW_XRCMD(xrDestroySession(m_session));
        m_session = XR_NULL_HANDLE;

        GlobalGraphicsPluginShutdownDevice();
    }

    InteractionManager& CompositionHelper::GetInteractionManager()
    {
        return *m_interactionManager;
    }

    XrInstance CompositionHelper::GetInstance() const
    {
        return m_instance;
    }

    XrSystemId CompositionHelper::GetSystemId() const
    {
        return m_systemId;
    }

    XrSession CompositionHelper::GetSession() const
    {
        return m_session;
    }

    std::vector<XrEnvironmentBlendMode> CompositionHelper::EnumerateEnvironmentBlendModes()
    {
        std::vector<XrEnvironmentBlendMode> environmentBlendModes;

        uint32_t countOutput;
        XRC_CHECK_THROW_XRCMD(xrEnumerateEnvironmentBlendModes(m_instance, m_systemId, m_primaryViewType, 0, &countOutput, nullptr));
        if (countOutput != 0) {
            environmentBlendModes.resize(countOutput, XR_ENVIRONMENT_BLEND_MODE_MAX_ENUM);
            XRC_CHECK_THROW_XRCMD(xrEnumerateEnvironmentBlendModes(m_instance, m_systemId, m_primaryViewType,
                                                                   (uint32_t)environmentBlendModes.size(), &countOutput,
                                                                   environmentBlendModes.data()));
        }

        return environmentBlendModes;
    }

    std::vector<XrViewConfigurationView> CompositionHelper::EnumerateConfigurationViews()
    {
        std::vector<XrViewConfigurationView> views;

        uint32_t countOutput;
        XRC_CHECK_THROW_XRCMD(xrEnumerateViewConfigurationViews(m_instance, m_systemId, m_primaryViewType, 0, &countOutput, nullptr));
        if (countOutput != 0) {
            views.resize(countOutput, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
            XRC_CHECK_THROW_XRCMD(xrEnumerateViewConfigurationViews(m_instance, m_systemId, m_primaryViewType, (uint32_t)views.size(),
                                                                    &countOutput, views.data()));
        }

        return views;
    }

    XrViewConfigurationProperties CompositionHelper::GetViewConfigurationProperties()
    {
        XrViewConfigurationProperties properties{XR_TYPE_VIEW_CONFIGURATION_PROPERTIES};
        XRC_CHECK_THROW_XRCMD(xrGetViewConfigurationProperties(m_instance, m_systemId, m_primaryViewType, &properties));
        return properties;
    }

    void CompositionHelper::BeginSession()
    {
        bool result = WaitUntilPredicateWithTimeout(
            [&] {
                XrEventDataBuffer eventData;
                while (m_privateEventReader->TryReadUntilEvent(eventData, XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED)) {
                    auto sessionStateChanged = reinterpret_cast<XrEventDataSessionStateChanged*>(&eventData);
                    if (sessionStateChanged->session == m_session && sessionStateChanged->state == XR_SESSION_STATE_READY) {
                        return true;
                    }
                }

                return false;
            },
            15s, 10ms);
        XRC_CHECK_THROW_MSG(result, "Failed to reach session ready state");

        XrSessionBeginInfo beginInfo{XR_TYPE_SESSION_BEGIN_INFO};
        beginInfo.primaryViewConfigurationType = m_primaryViewType;
        XRC_CHECK_THROW_XRCMD(xrBeginSession(m_session, &beginInfo));
    }

    std::tuple<XrViewState, std::vector<XrView>> CompositionHelper::LocateViews(XrSpace space, XrTime displayTime)
    {
        XrViewLocateInfo viewLocateInfo{XR_TYPE_VIEW_LOCATE_INFO};
        viewLocateInfo.displayTime = displayTime;
        viewLocateInfo.space = space;
        viewLocateInfo.viewConfigurationType = m_primaryViewType;
        XrViewState viewState{XR_TYPE_VIEW_STATE};
        std::vector<XrView> views(m_projectionViewCount, {XR_TYPE_VIEW});
        uint32_t viewCount = m_projectionViewCount;
        XRC_CHECK_THROW_XRCMD(xrLocateViews(m_session, &viewLocateInfo, &viewState, viewCount, &viewCount, views.data()));

        return std::make_tuple(viewState, std::move(views));
    }

    void CompositionHelper::ChangeEnvironmentBlendMode(XrEnvironmentBlendMode environmentBlendMode)
    {
        auto supported = EnumerateEnvironmentBlendModes();
        if (std::find(supported.begin(), supported.end(), environmentBlendMode) == supported.end()) {
            Throw("Blend mode is not supported");
        }
        currentEnvironmentBlendMode = environmentBlendMode;
    }

    XrEnvironmentBlendMode CompositionHelper::GetEnvironmentBlendMode() const noexcept
    {
        return currentEnvironmentBlendMode;
    }

    void CompositionHelper::SetDefaultEnvironmentBlendMode(EnvironmentBlendModePreference preference)
    {
        auto supportedBlendModes = EnumerateEnvironmentBlendModes();

        auto getPreferredAndSupportedMode = [&preference](XrEnvironmentBlendMode supportedBlendMode) {
            if (preference == EnvironmentBlendModePreference::PreferOpaque) {
                return supportedBlendMode == XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
            }
            else if (preference == EnvironmentBlendModePreference::PreferPassthrough) {
                return supportedBlendMode == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND ||
                       supportedBlendMode == XR_ENVIRONMENT_BLEND_MODE_ADDITIVE;
            }
            // Either PreferRuntimeDefault case, or the runtime does not support any environmentBlendMode of the given preference
            return false;
        };

        // Iterate in runtime preference over supported environmentBlendModes and find the first one that matches the given preference
        auto it = std::find_if(supportedBlendModes.begin(), supportedBlendModes.end(), getPreferredAndSupportedMode);

        if (it != supportedBlendModes.end()) {
            currentEnvironmentBlendMode = *it;
        }
        else {
            // No preference, or the runtime does not support any environmentBlendMode of the given preference
            currentEnvironmentBlendMode = supportedBlendModes[0];
        }
    }

    void CompositionHelper::EndFrame(XrTime predictedDisplayTime, std::vector<XrCompositionLayerBaseHeader*> layers,
                                     bool showTestNameQuad /* = true */)
    {
        // In headless mode (no graphics plugin), the swapchain is never created.
        if (showTestNameQuad && m_testNameQuad.subImage.swapchain != XR_NULL_HANDLE) {
            layers.push_back(reinterpret_cast<XrCompositionLayerBaseHeader*>(&m_testNameQuad));
        }

        XrFrameEndInfo frameEndInfo{XR_TYPE_FRAME_END_INFO};
        frameEndInfo.environmentBlendMode = currentEnvironmentBlendMode;
        frameEndInfo.displayTime = predictedDisplayTime;
        frameEndInfo.layerCount = (uint32_t)layers.size();
        frameEndInfo.layers = layers.data();
        XRC_CHECK_THROW_XRCMD(xrEndFrame(m_session, &frameEndInfo));
    }

    EventQueue& CompositionHelper::GetEventQueue() const
    {
        return *m_eventQueue;
    }

    void CompositionHelper::PollEvents()
    {
        XrEventDataBuffer eventBuffer;
        while (m_privateEventReader->TryReadNext(eventBuffer)) {
            if (eventBuffer.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
                auto sessionState = reinterpret_cast<XrEventDataSessionStateChanged*>(&eventBuffer);

                // The composition frame loop should always be running, otherwise something unexpected happened (perhaps a conformance bug
                // or the runtime wants to move the session to IDLE which the user shouldn't have requested during conformance).
                if (sessionState->state != XR_SESSION_STATE_READY && sessionState->state != XR_SESSION_STATE_SYNCHRONIZED &&
                    sessionState->state != XR_SESSION_STATE_VISIBLE && sessionState->state != XR_SESSION_STATE_FOCUSED) {
                    FAIL("Unexpected transition to session state " << sessionState->state);
                }
                m_sessionState = sessionState->state;
            }
        }
    }

    const XrSwapchainImageBaseHeader* CompositionHelper::AcquireWaitImage(XrSwapchain swapchain)
    {
        uint32_t colorImageIndex;
        XrSwapchainImageAcquireInfo acquireInfo{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
        XRC_CHECK_THROW_XRCMD(xrAcquireSwapchainImage(swapchain, &acquireInfo, &colorImageIndex));

        XrSwapchainImageWaitInfo waitInfo{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        waitInfo.timeout = XR_INFINITE_DURATION;  // Call can block waiting for image to become available for writing.
        XRC_CHECK_THROW_XRCMD(xrWaitSwapchainImage(swapchain, &waitInfo));

        m_swapchainImages[swapchain]->AcquireAndWaitDepthSwapchainImage(colorImageIndex);

        const XrSwapchainImageBaseHeader* image = nullptr;

        {
            std::unique_lock<std::mutex> lock(m_mutex);
            image = m_swapchainImages[swapchain]->GetGenericColorImage(colorImageIndex);
        }
        return image;
    }

    void CompositionHelper::ReleaseImage(XrSwapchain swapchain)
    {
        XrSwapchainImageReleaseInfo releaseInfo{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        XRC_CHECK_THROW_XRCMD(xrReleaseSwapchainImage(swapchain, &releaseInfo));
        m_swapchainImages[swapchain]->ReleaseDepthSwapchainImage();
    }

    void CompositionHelper::AcquireWaitReleaseImage(XrSwapchain swapchain,
                                                    const std::function<void(const XrSwapchainImageBaseHeader*)>& doUpdate)
    {
        const XrSwapchainImageBaseHeader* image = AcquireWaitImage(swapchain);

        doUpdate(image);

        ReleaseImage(swapchain);
    }

    XrSpace CompositionHelper::CreateReferenceSpace(XrReferenceSpaceType type, XrPosef pose /*= Pose::Identity */)
    {
        XrSpace space;
        XrReferenceSpaceCreateInfo createInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        createInfo.poseInReferenceSpace = pose;
        createInfo.referenceSpaceType = type;
        XRC_CHECK_THROW_XRCMD(xrCreateReferenceSpace(m_session, &createInfo, &space));

        std::scoped_lock<std::mutex> lock(m_mutex);
        m_spaces.push_back(space);
        return space;
    }

    XrSwapchainCreateInfo CompositionHelper::DefaultColorSwapchainCreateInfo(uint32_t width, uint32_t height,
                                                                             XrSwapchainCreateFlags createFlags /*= 0*/,
                                                                             int64_t format /*= -1*/)
    {
        if (format == -1) {  // Is -1 a safe "uninitialized" value?
            format = m_defaultColorFormat;
        }

        XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        createInfo.arraySize = 1;
        createInfo.format = format;
        createInfo.width = width;
        createInfo.height = height;
        createInfo.mipCount = 1;
        createInfo.faceCount = 1;
        createInfo.sampleCount = 1;
        createInfo.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
        createInfo.createFlags = createFlags;
        return createInfo;
    }

    XrSwapchainCreateInfo CompositionHelper::DefaultDepthSwapchainCreateInfo(uint32_t width, uint32_t height,
                                                                             XrSwapchainCreateFlags createFlags /*= 0*/,
                                                                             int64_t format /*= -1*/)
    {
        if (format == -1) {  // Is -1 a safe "uninitialized" value?
            format = m_defaultDepthFormat;
        }

        XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        createInfo.arraySize = 1;
        createInfo.format = format;
        createInfo.width = width;
        createInfo.height = height;
        createInfo.mipCount = 1;
        createInfo.faceCount = 1;
        createInfo.sampleCount = 1;
        createInfo.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        createInfo.createFlags = createFlags;
        return createInfo;
    }

    XrSwapchain CompositionHelper::CreateSwapchain(const XrSwapchainCreateInfo& createInfo)
    {
        if (!GetGlobalData().IsUsingGraphicsPlugin()) {
            return XR_NULL_HANDLE;
        }

        XrSwapchain swapchain;
        XRC_CHECK_THROW_XRCMD(xrCreateSwapchain(m_session, &createInfo, &swapchain));

        std::scoped_lock<std::mutex> lock(m_mutex);

        // Cache the swapchain create info and image structs.
        m_createdSwapchains.insert({swapchain, createInfo});

        // Cache the swapchain image structs.
        uint32_t imageCount;
        XRC_CHECK_THROW_XRCMD(xrEnumerateSwapchainImages(swapchain, 0, &imageCount, nullptr));

        ISwapchainImageData* swapchainImages = GetGlobalData().graphicsPlugin->AllocateSwapchainImageData(imageCount, createInfo);
        XRC_CHECK_THROW_XRCMD(xrEnumerateSwapchainImages(swapchain, imageCount, &imageCount, swapchainImages->GetColorImageArray()));
        m_swapchainImages[swapchain] = swapchainImages;

        return swapchain;
    }

    std::pair<XrSwapchain, XrSwapchain> CompositionHelper::CreateSwapchainWithDepth(const XrSwapchainCreateInfo& createInfo,
                                                                                    const XrSwapchainCreateInfo& depthCreateInfo)
    {
        if (!GetGlobalData().IsUsingGraphicsPlugin()) {
            return std::make_pair(XR_NULL_HANDLE, XR_NULL_HANDLE);
        }

        XrSwapchain swapchain;
        XRC_CHECK_THROW_XRCMD(xrCreateSwapchain(m_session, &createInfo, &swapchain));

        XrSwapchain depthSwapchain;
        XRC_CHECK_THROW_XRCMD(xrCreateSwapchain(m_session, &depthCreateInfo, &depthSwapchain));

        std::scoped_lock<std::mutex> lock(m_mutex);

        // Cache the swapchain create info and image structs.
        m_createdSwapchains.insert({swapchain, createInfo});
        m_createdSwapchains.insert({depthSwapchain, depthCreateInfo});

        // Cache the swapchain image structs.
        uint32_t imageCount;
        XRC_CHECK_THROW_XRCMD(xrEnumerateSwapchainImages(swapchain, 0, &imageCount, nullptr));

        ISwapchainImageData* swapchainImages = GetGlobalData().graphicsPlugin->AllocateSwapchainImageDataWithDepthSwapchain(
            imageCount, createInfo, depthSwapchain, depthCreateInfo);
        XRC_CHECK_THROW_XRCMD(xrEnumerateSwapchainImages(swapchain, imageCount, &imageCount, swapchainImages->GetColorImageArray()));
        XRC_CHECK_THROW_XRCMD(xrEnumerateSwapchainImages(depthSwapchain, imageCount, &imageCount, swapchainImages->GetDepthImageArray()));
        m_swapchainImages[swapchain] = swapchainImages;

        return std::make_pair(swapchain, depthSwapchain);
    }

    void CompositionHelper::DestroySwapchain(XrSwapchain swapchain)
    {
        // All submitted commands that refer to the swapchain must have completed before destroying it,
        // including those submitted by the runtime.
        if (GetGlobalData().IsUsingGraphicsPlugin()) {
            GetGlobalData().graphicsPlugin->Flush();
        }

        // Drop all associated resources.
        auto it = m_swapchainImages.find(swapchain);
        if (it != m_swapchainImages.end())
            it->second->Reset();

        XRC_CHECK_THROW_XRCMD(xrDestroySwapchain(swapchain));

        std::scoped_lock<std::mutex> lock(m_mutex);
        XRC_CHECK_THROW(1 == m_createdSwapchains.erase(swapchain));
        if (it != m_swapchainImages.end())
            XRC_CHECK_THROW(1 == m_swapchainImages.erase(swapchain));
    }

    XrSwapchain CompositionHelper::CreateStaticSwapchainSolidColor(const XrColor4f& color, XrExtent2Di size /*= {256, 256} */)
    {
        RGBAImage image(size.width, size.height);
        image.DrawRect(0, 0, size.width, size.height, color);

        return CreateStaticSwapchainImage(image);
    }

    XrSwapchain CompositionHelper::CreateStaticSwapchainImage(const RGBAImage& rgbaImage)
    {
        if (!GetGlobalData().IsUsingGraphicsPlugin()) {
            return XR_NULL_HANDLE;
        }

        // The swapchain format must be R8G8B8A8 UNORM to match the RGBAImage format.
        const int64_t format = GetGlobalData().graphicsPlugin->GetSRGBA8Format();
        auto swapchainCreateInfo =
            DefaultColorSwapchainCreateInfo(rgbaImage.width, rgbaImage.height, XR_SWAPCHAIN_CREATE_STATIC_IMAGE_BIT, format);
        swapchainCreateInfo.usageFlags |= XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
        const XrSwapchain swapchain = CreateSwapchain(swapchainCreateInfo);

        RGBAImage srgbImage = rgbaImage;
        if (!rgbaImage.isSrgb)
            srgbImage.ConvertToSRGB();
        AcquireWaitReleaseImage(swapchain, [&](const XrSwapchainImageBaseHeader* swapchainImage) {
            GetGlobalData().graphicsPlugin->CopyRGBAImage(swapchainImage, 0, srgbImage);
        });

        return swapchain;
    }

    XrSwapchainSubImage CompositionHelper::MakeDefaultSubImage(XrSwapchain swapchain, uint32_t imageArrayIndex /*= 0*/)
    {
        std::scoped_lock<std::mutex> lock(m_mutex);

        XrSwapchainSubImage subImage;
        subImage.swapchain = swapchain;
        if (GetGlobalData().IsUsingGraphicsPlugin()) {
            // Look up the swapchain creation details to get default width/height.
            auto swapchainInfoIt = m_createdSwapchains.find(swapchain);
            XRC_CHECK_THROW_MSG(swapchainInfoIt != m_createdSwapchains.end(), "Not a tracked swapchain");
            subImage.imageRect = {{0, 0}, {(int32_t)swapchainInfoIt->second.width, (int32_t)swapchainInfoIt->second.height}};
        }
        subImage.imageArrayIndex = imageArrayIndex;
        return subImage;
    }

    XrCompositionLayerQuad* CompositionHelper::CreateQuadLayer(XrSwapchain swapchain, XrSpace space, float width,
                                                               XrPosef pose /*= Pose::Identity */)
    {
        XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
        quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
        quad.pose = pose;
        quad.space = space;
        quad.subImage = MakeDefaultSubImage(swapchain);
        quad.size = {width, width * quad.subImage.imageRect.extent.height / quad.subImage.imageRect.extent.width};

        std::scoped_lock<std::mutex> lock(m_mutex);
        m_quads.push_back(quad);
        return &m_quads.back();
    }

    XrCompositionLayerProjection* CompositionHelper::CreateProjectionLayer(XrSpace space)
    {
        std::scoped_lock<std::mutex> lock(m_mutex);

        // Allocate projection views and store.
        XRC_CHECK_THROW_MSG(m_projectionViewCount > 0, "m_projectionViewCount empty");
        XrCompositionLayerProjectionView init{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        // Make sure the pose is valid
        init.pose.orientation.w = 1.0f;
        std::vector<XrCompositionLayerProjectionView> projViews(m_projectionViewCount, init);
        m_projectionViews.push_back(std::move(projViews));

        // Allocate projection and store.
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        projection.space = space;
        projection.viewCount = (uint32_t)m_projectionViews.back().size();
        projection.views = m_projectionViews.back().data();
        projection.layerFlags =
            currentEnvironmentBlendMode == XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND ? XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT : 0;
        m_projections.push_back(projection);

        return &m_projections.back();
    }

    BaseProjectionLayerHelper::BaseProjectionLayerHelper(CompositionHelper& compositionHelper, XrReferenceSpaceType spaceType)
        : m_compositionHelper(compositionHelper), m_localSpace(compositionHelper.CreateReferenceSpace(spaceType))
    {
        const std::vector<XrViewConfigurationView> viewProperties = compositionHelper.EnumerateConfigurationViews();

        m_projLayer = compositionHelper.CreateProjectionLayer(m_localSpace);
        for (uint32_t j = 0; j < m_projLayer->viewCount; j++) {
            const XrSwapchain swapchain = compositionHelper.CreateSwapchain(compositionHelper.DefaultColorSwapchainCreateInfo(
                viewProperties[j].recommendedImageRectWidth, viewProperties[j].recommendedImageRectHeight));
            const_cast<XrSwapchainSubImage&>(m_projLayer->views[j].subImage) = compositionHelper.MakeDefaultSubImage(swapchain, 0);
            m_swapchains.push_back(swapchain);
        }
    }

    // out of line to provide key function
    BaseProjectionLayerHelper::ViewRenderer::~ViewRenderer() = default;

    XrCompositionLayerBaseHeader* BaseProjectionLayerHelper::TryGetUpdatedProjectionLayer(
        XrEnvironmentBlendMode ebm, const XrFrameState& frameState, ViewRenderer& renderer,
        const std::tuple<XrViewState, std::vector<XrView>>* viewDataIn /* = nullptr */)
    {
        std::tuple<XrViewState, std::vector<XrView>> viewData;
        if (viewDataIn != nullptr) {
            viewData = *viewDataIn;
        }
        else {
            viewData = m_compositionHelper.LocateViews(m_localSpace, frameState.predictedDisplayTime);
        }
        const auto& viewState = std::get<XrViewState>(viewData);

        if (viewState.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT && viewState.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) {
            const auto& views = std::get<std::vector<XrView>>(viewData);

            // Render into each view swapchain using the recommended view fov and pose.
            for (uint32_t viewIndex = 0; viewIndex < GetViewCount(); viewIndex++) {
                m_compositionHelper.AcquireWaitReleaseImage(m_swapchains[viewIndex], [&](const XrSwapchainImageBaseHeader* swapchainImage) {
                    auto& projectionView = const_cast<XrCompositionLayerProjectionView&>(m_projLayer->views[viewIndex]);
                    auto& view = views[viewIndex];
                    projectionView.fov = view.fov;
                    projectionView.pose = view.pose;
                    renderer.RenderView(*this, viewIndex, viewState, view, ebm, projectionView, swapchainImage);
                });
            }

            return reinterpret_cast<XrCompositionLayerBaseHeader*>(m_projLayer);
        }
        // Cannot use the projection layer because the swapchains it uses may not have ever been acquired and released.
        return nullptr;
    }

}  // namespace Conformance
