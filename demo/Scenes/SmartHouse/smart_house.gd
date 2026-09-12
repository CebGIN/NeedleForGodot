extends Node3D


var agent: NeedleAgent
var query_thread: Thread
@export var spot_light_3d: SpotLight3D

@export var cold : Color
@export var hot : Color

func _ready():
	query_thread = Thread.new()
	agent = NeedleAgent.new()
	var tools : String = FileAccess.open("res://tools.json", FileAccess.READ).get_as_text()
	agent.set_tools(tools)
	
	# Load the model
	agent.load_model(agent.get_default_cactus_path())

func submit_text(text : String, source : LineEdit):
	if text.is_empty(): return
	# Run complete() in a thread to avoid blocking the game
	query_thread.start(agent.complete.bind(text))
	source.text = ""
	

func _process(_delta: float) -> void:
	if query_thread.is_started() and not query_thread.is_alive():
		var result: Dictionary = query_thread.wait_to_finish()
		for tool in result.function_calls : call(tool.name, tool.arguments)
		agent.reset()

func set_lights(args : Dictionary) -> void :
	spot_light_3d.visible = true if args.get("state", "off") == "on" else false
	spot_light_3d.light_energy =  args.get("brightness", 90) / 50

func set_thermostat(args : Dictionary) -> void :
	var color : Color = lerp(cold, hot, clampf(args.get("temperature", 50.0)  + 10, 0, 110) / 110)
	spot_light_3d.light_color = color
