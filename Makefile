.PHONY: run test selftest chat agents docker-build docker-up clean

run:
	python -m aura serve

test:
	pytest -q

selftest:
	python -m aura selftest

chat:
	python -m aura chat

agents:
	python -m aura agents

docker-build:
	docker build -t aura-vtuber .

docker-up:
	docker compose up -d

clean:
	rm -rf .pytest_cache aura-data __pycache__
