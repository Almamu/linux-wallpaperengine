#pragma once

#include "ConditionInfo.h"
#include "Types.h"

#include <functional>
#include <glm/glm.hpp>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace WallpaperEngine::Data::Model {
struct ScriptContext {
    struct Object {
	int id;
	std::string name;
    } object;
};

/**
 * Class that represents different types of dynamic values
 */
class DynamicValue {
public:
    enum UnderlyingType {
	Null = 0,
	Vec4 = 4,
	Vec3 = 5,
	Vec2 = 6,
	Float = 7,
	Int = 8,
	Boolean = 9,
	String = 10,
    };

    enum UpdateSource {
	Initialization = 0,
	Script = 1,
	User = 2,
    };

    DynamicValue () = default;
    DynamicValue (const DynamicValue& other);
    explicit DynamicValue (const glm::vec4& value);
    explicit DynamicValue (const glm::vec3& value);
    explicit DynamicValue (const glm::vec2& value);
    explicit DynamicValue (float value);
    explicit DynamicValue (int value);
    explicit DynamicValue (bool value);
    explicit DynamicValue (const std::string& value);
    explicit DynamicValue (const Model::Color& value);
    virtual ~DynamicValue ();

    [[nodiscard]] std::shared_ptr<const bool> getAliveFlag () const { return m_aliveFlag; }

    [[nodiscard]] const glm::vec4& getVec4 () const;
    [[nodiscard]] const glm::vec3& getVec3 () const;
    [[nodiscard]] const glm::vec2& getVec2 () const;
    [[nodiscard]] const float& getFloat () const;
    // Shader controls marked rad2deg store radians but expose degrees to SceneScript.
    void setScriptDegrees (bool degrees) { m_scriptDegrees = degrees; }
    [[nodiscard]] bool usesScriptDegrees () const { return m_scriptDegrees; }
    [[nodiscard]] float getScriptFloat () const { return m_scriptDegrees ? glm::degrees (m_float) : m_float; }
    [[nodiscard]] float fromScriptFloat (float value) const { return m_scriptDegrees ? glm::radians (value) : value; }
    [[nodiscard]] const int& getInt () const;
    [[nodiscard]] const bool& getBool () const;
    [[nodiscard]] const std::string& getString () const;
    [[nodiscard]] UnderlyingType getType () const;
    [[nodiscard]] virtual std::string toString () const;

    virtual void update (float newValue, UpdateSource source);
    virtual void update (int newValue, UpdateSource source);
    virtual void update (bool newValue, UpdateSource source);
    virtual void update (const glm::vec2& newValue, UpdateSource source);
    virtual void update (const glm::vec3& newValue, UpdateSource source);
    virtual void update (const glm::vec4& newValue, UpdateSource source);
    virtual void update (const std::string& newValue, UpdateSource source);
    virtual void update (const Model::Color& newValue, UpdateSource source);
    virtual void update (const DynamicValue& other, UpdateSource source);
    /**
     * Sets the current value to null
     */
    virtual void update (UpdateSource source);

    /**
     * Registers the given callback to be called when the value changes
     *
     * @param callback
     *
     * @return The de-register function to call when the listener is no longer needed
     */
    std::function<void ()> listen (const std::function<void (const DynamicValue&, UpdateSource)>& callback);
    /**
     * Connects the current instance to the given instance, updating this instance's value
     * based on the given instance's value
     *
     * @param other
     *
     * @return The de-register function to call when the listener is no longer needed
     */
    void connect (DynamicValue* other);
    void connect (DynamicValue* other, std::optional<UnderlyingType> scalarVectorType);

    /**
     * Disconnects the current instance from all the connections to stop notifying
     * new value changes
     */
    void disconnect ();

    /**
     * Associates a condition with the dynamic value to apply proper checks
     *
     * @param condition
     */
    void attachCondition (const ConditionInfo& condition);
    /**
     * Associates a script source with the dynamic value to allow for dynamic updates
     *
     * @param source The script code to associate to this value
     */
    void setScriptSource (const std::string& source);
    /**
     * Clears the associated script to this dynamic value
     */
    void clearScriptSource ();
    /**
     * @return The current script source associated with this dynamic value
     */
    [[nodiscard]] const std::optional<std::string>& getScriptSource () const;
    /**
     * @return The script properties associated with this dynamic value (if any)
     */
    [[nodiscard]] std::map<std::string, UserSettingUniquePtr>& getProperties ();
    /**
     * Updates the script properties associated with this dynamic value
     */
    void setProperties (std::map<std::string, UserSettingUniquePtr> properties);

private:
    // A setting samples the cached value and its animation in one call per frame.
    friend struct UserSetting;

    /**
     * Notifies any listeners that the value has changed
     */
    void propagate (UpdateSource source) const;
    void copyValue (const DynamicValue& other, UpdateSource source, UnderlyingType type);

    std::shared_ptr<bool> m_aliveFlag = std::make_shared<bool> (true);
    std::list<std::function<void (const DynamicValue&, UpdateSource)>> m_listeners = {};
    std::vector<std::function<void ()>> m_connections = {};
    std::optional<std::string> m_scriptSource = std::nullopt;

    glm::vec4 m_vec4 = {};
    glm::vec3 m_vec3 = {};
    glm::vec2 m_vec2 = {};
    float m_float = 0.0f;
    int m_int = 0;
    bool m_bool = false;
    bool m_scriptDegrees = false;
    std::string m_string;
    UnderlyingType m_type = Null;
    std::optional<ConditionInfo> m_condition = std::nullopt;
    /** All the properties this script takes in */
    std::map<std::string, UserSettingUniquePtr> m_properties;
};
}
