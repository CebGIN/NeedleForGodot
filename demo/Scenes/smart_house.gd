extends Node3D


var agent: NeedleAgent
var query_thread: Thread
@export var tools: String

func _ready():
	query_thread = Thread.new()
	agent = NeedleAgent.new()
	agent.set_tools(tools)
	
	# Load the model
	agent.load_model("res://addons/needle_for_godot/models/needle2.cact")

func submit_text(text : String):
	if text.is_empty(): return
	# Run complete() in a thread to avoid blocking the game
	query_thread.start(agent.complete.bind(text))

func _process(_delta: float) -> void:
	if query_thread.is_started() and not query_thread.is_alive():
		var result: Dictionary = query_thread.wait_to_finish()
		var text: String = "Result:\n" + JSON.stringify(result, "  ")
		agent.reset()
