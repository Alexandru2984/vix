#pragma once

#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace arena
{
  struct Obstacle
  {
    double x{0.0};
    double y{0.0};
    double w{0.0};
    double h{0.0};
  };

  class World
  {
  public:
    static constexpr double playerRadius = 18.0;

    // The first map; the full rotation is available through maps().
    World();

    [[nodiscard]] static const std::vector<World> &maps();
    // Index into maps(), or maps().size() when the id is unknown.
    [[nodiscard]] static std::size_t indexOf(std::string_view id);

    [[nodiscard]] const std::string &id() const noexcept { return id_; }
    [[nodiscard]] const std::string &name() const noexcept { return name_; }

    [[nodiscard]] double width() const noexcept { return width_; }
    [[nodiscard]] double height() const noexcept { return height_; }
    [[nodiscard]] const std::vector<Obstacle> &obstacles() const noexcept { return obstacles_; }

    [[nodiscard]] std::pair<double, double> randomSpawn(std::mt19937 &rng) const;
    [[nodiscard]] bool collides(double x, double y, double radius = playerRadius) const;
    void clampToBounds(double &x, double &y, double radius = playerRadius) const;
    [[nodiscard]] nlohmann::json toJson() const;

  private:
    World(std::string id, std::string name, std::vector<Obstacle> obstacles);

    std::string id_;
    std::string name_;
    double width_{2000.0};
    double height_{1200.0};
    std::vector<Obstacle> obstacles_;
  };
}
