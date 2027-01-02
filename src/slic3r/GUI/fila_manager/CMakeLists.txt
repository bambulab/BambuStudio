# GUI/fila_manager
# Filament Manager — inventory, WebView UI, AMS sync

list(APPEND SLIC3R_GUI_SOURCES
    GUI/fila_manager/wgtFilaManagerFeature.h
    GUI/fila_manager/wgtFilaManagerFeature.cpp
    GUI/fila_manager/wgtFilaManagerStore.h
    GUI/fila_manager/wgtFilaManagerStore.cpp
    GUI/fila_manager/wgtFilaManagerPanel.h
    GUI/fila_manager/wgtFilaManagerPanel.cpp
    GUI/fila_manager/wgtFilaManagerSync.h
    GUI/fila_manager/wgtFilaManagerSync.cpp
    GUI/fila_manager/wgtFilaManagerCloudClient.h
    GUI/fila_manager/wgtFilaManagerCloudClient.cpp
    GUI/fila_manager/wgtFilaManagerCloudSync.h
    GUI/fila_manager/wgtFilaManagerCloudSync.cpp
    GUI/fila_manager/wgtFilaManagerCloudDispatcher.h
    GUI/fila_manager/wgtFilaManagerCloudDispatcher.cpp
    GUI/fila_manager/FilamentUsageCache.h
    GUI/fila_manager/FilamentUsageCache.cpp
    GUI/fila_manager/FilamentUsageSlicer.h
    GUI/fila_manager/FilamentUsageSlicer.cpp
    GUI/fila_manager/FilamentPlanner.h
    GUI/fila_manager/FilamentPlanner.cpp
    GUI/fila_manager/FilamentPlanService.h
    GUI/fila_manager/FilamentPlanService.cpp
    GUI/fila_manager/FilamentStore.h
    GUI/fila_manager/FilamentStore.cpp
    GUI/fila_manager/AmsAutoPushThrottle.h
    GUI/fila_manager/AmsAutoPushThrottle.cpp
)
set(SLIC3R_GUI_SOURCES ${SLIC3R_GUI_SOURCES} PARENT_SCOPE)
