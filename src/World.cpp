#include "World.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>

namespace arena
{
  World::World(std::string id, std::string name, std::vector<Obstacle> obstacles)
      : id_(std::move(id)), name_(std::move(name)), obstacles_(std::move(obstacles))
  {
  }

  World::World()
      : World("center", "Center Court",
              {{420.0, 260.0, 240.0, 80.0},
               {820.0, 640.0, 120.0, 260.0},
               {1280.0, 220.0, 320.0, 90.0},
               {1450.0, 780.0, 180.0, 180.0},
               {250.0, 860.0, 280.0, 100.0}})
  {
  }

  const std::vector<World> &World::maps()
  {
    static const std::vector<World> all{
        World(),
        // Four corner brackets around an open middle.
        World("cage", "The Cage",
              {{400.0, 250.0, 260.0, 60.0},
               {400.0, 310.0, 60.0, 200.0},
               {1340.0, 250.0, 260.0, 60.0},
               {1540.0, 310.0, 60.0, 200.0},
               {400.0, 890.0, 260.0, 60.0},
               {400.0, 690.0, 60.0, 200.0},
               {1340.0, 890.0, 260.0, 60.0},
               {1540.0, 690.0, 60.0, 200.0}}),
        // Rows of containers with lanes between them.
        World("harbor", "Harbor",
              {{300.0, 190.0, 360.0, 90.0},
               {300.0, 430.0, 220.0, 90.0},
               {300.0, 680.0, 220.0, 90.0},
               {300.0, 920.0, 360.0, 90.0},
               {860.0, 130.0, 90.0, 230.0},
               {1050.0, 840.0, 90.0, 230.0},
               {1340.0, 190.0, 360.0, 90.0},
               {1480.0, 430.0, 220.0, 90.0},
               {1480.0, 680.0, 220.0, 90.0},
               {1340.0, 920.0, 360.0, 90.0}}),
        // Small scattered blocks that reward tight turns.
        World("rooftop", "Rooftop",
              {{500.0, 520.0, 120.0, 120.0},
               {1380.0, 560.0, 120.0, 120.0},
               {740.0, 210.0, 120.0, 120.0},
               {1140.0, 870.0, 120.0, 120.0},
               {240.0, 220.0, 160.0, 80.0},
               {1600.0, 900.0, 160.0, 80.0},
               {240.0, 860.0, 80.0, 160.0},
               {1680.0, 180.0, 80.0, 160.0},
               {1120.0, 160.0, 70.0, 70.0},
               {810.0, 970.0, 70.0, 70.0}})};
    return all;
  }

  std::size_t World::indexOf(std::string_view id)
  {
    const auto &all = maps();
    return static_cast<std::size_t>(std::distance(all.begin(), std::find_if(all.begin(), all.end(), [id](const World &world)
                                                                          { return world.id() == id; })));
  }

  std::pair<double, double> World::randomSpawn(std::mt19937 &rng) const
  {
    std::uniform_real_distribution<double> xdist(playerRadius + 20.0, width_ - playerRadius - 20.0);
    std::uniform_real_distribution<double> ydist(playerRadius + 20.0, height_ - playerRadius - 20.0);

    for (int i = 0; i < 80; ++i)
    {
      double x = xdist(rng);
      double y = ydist(rng);
      if (!collides(x, y))
      {
        return {x, y};
      }
    }

    return {width_ * 0.5, height_ * 0.5};
  }

  bool World::collides(double x, double y, double radius) const
  {
    if (x < radius || y < radius || x > width_ - radius || y > height_ - radius)
    {
      return true;
    }

    for (const auto &o : obstacles_)
    {
      const double nearestX = std::clamp(x, o.x, o.x + o.w);
      const double nearestY = std::clamp(y, o.y, o.y + o.h);
      const double dx = x - nearestX;
      const double dy = y - nearestY;
      if ((dx * dx + dy * dy) < radius * radius)
      {
        return true;
      }
    }

    return false;
  }

  void World::clampToBounds(double &x, double &y, double radius) const
  {
    x = std::clamp(x, radius, width_ - radius);
    y = std::clamp(y, radius, height_ - radius);
  }

  nlohmann::json World::toJson() const
  {
    nlohmann::json obstacles = nlohmann::json::array();
    for (const auto &o : obstacles_)
    {
      obstacles.push_back({{"x", o.x}, {"y", o.y}, {"w", o.w}, {"h", o.h}});
    }

    return {
        {"id", id_},
        {"name", name_},
        {"width", width_},
        {"height", height_},
        {"obstacles", obstacles}};
  }
}
