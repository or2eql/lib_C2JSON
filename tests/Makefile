SUBDIRS = c2json hotplugging state-machine network all

all:
	@for dir in $(SUBDIRS); do \
		$(MAKE) -C $$dir all || exit 1; \
	done

run: all
	$(MAKE) -C c2json run
	$(MAKE) -C hotplugging run
	$(MAKE) -C state-machine run
	$(MAKE) -C all run
	@echo "Hinweis: Netzwerk-Server-Test startet interaktiv via 'make -C network run' oder automatisiert via 'make valgrind'."

valgrind: all
	@for dir in $(SUBDIRS); do \
		echo "=== Valgrind: $$dir ==="; \
		$(MAKE) -C $$dir valgrind || exit 1; \
	done
	@echo "=== Alle Valgrind-Tests erfolgreich bestanden! ==="

clean:
	@for dir in $(SUBDIRS); do \
		$(MAKE) -C $$dir clean || exit 1; \
	done

.PHONY: all run valgrind clean
