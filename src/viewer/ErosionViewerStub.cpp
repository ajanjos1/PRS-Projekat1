// Zamjena za prikaz kroz renderer kad je program izgrađen sa PRS_WITH_RENDERER=OFF.
#include "ErosionViewer.hpp"

namespace prs::viewer
{
    bool rendererAvailable() { return false; }

    std::string showErodedTerrain(const ErodedTerrainView&)
    {
        return "program je izgrađen bez renderera (CMake opcija PRS_WITH_RENDERER=OFF)";
    }
}
